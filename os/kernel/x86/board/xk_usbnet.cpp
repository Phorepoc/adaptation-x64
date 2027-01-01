// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0 OR GPL-2.0-or-later

// xk_usbnet.cpp -- a USB Ethernet adapter (pheusb phe_usb_ure.c: RTL8152/8153) as the system's network card, on a computer
// without a card that xk_e1000.cpp knows. It is the PDD of the real Ethernet LDD, as the one there.
//
// The adapter's code runs on the USB thread only, the LDD's on DfcQue0. Between them lie two rings of whole frames, each with
// one writer and one reader: received frames go up through iRx, and Send() puts a frame into iTx, which the USB thread empties on
// its next pass (phe_usb_kick() starts one at once). A frame that the LDD has no buffer for stays in the ring and is offered again
// a millisecond later. The adapter may come and go at any time; without one Send() fails and the PDD cannot be opened.
#include <kernel/kern_priv.h>
#include <ethernet.h>
extern "C" {
#include "phe_usb_ure.h"
void phe_usb_kick(void);
}

static const TInt KFrameMax = 1514;

template <TInt N> class TFrameRing							// N = a power of two
	{
public:
	struct SFrame { TInt iLength; TUint8 iData[KFrameMax + 6]; };
	SFrame* Free()		{ return iIn - __atomic_load_n(&iOut, __ATOMIC_ACQUIRE) < (TUint32)N ? &iFrame[iIn % N] : NULL; }
	void Put()			{ __atomic_store_n(&iIn, iIn + 1, __ATOMIC_RELEASE); }
	SFrame* First()		{ return iOut != __atomic_load_n(&iIn, __ATOMIC_ACQUIRE) ? &iFrame[iOut % N] : NULL; }
	void Drop()			{ __atomic_store_n(&iOut, iOut + 1, __ATOMIC_RELEASE); }
private:
	TUint32 iIn, iOut;
	SFrame iFrame[N];
	};

class DUsbNetPdd;

class DUsbNet : public DBase
	{
public:
	DUsbNet(TDfcQue* aQ) : iQ(aQ), iRxDfc(RxDfcFn, this, aQ, 1), iRetry(RetryFn, this) {}
	static void State(void* aSelf, int aPresent, int aLink, const unsigned char aMac[6]);
	static void Rx(void* aSelf, const unsigned char* aFrame, unsigned int aLength);
	static void Poll(void* aSelf);
	static void RxDfcFn(TAny* aSelf);
	static void RetryFn(TAny* aSelf)	{ ((DUsbNet*)aSelf)->iRxDfc.Add(); }
	TInt Send(const TDesC8& aFrame);
public:
	TDfcQue* iQ;											// the LDD's side runs on it
	TFrameRing<256> iRx;									// more than a full TCP window
	TFrameRing<64> iTx;
	volatile TBool iPresent, iLink;
	TUint8 iMac[6];
	DUsbNetPdd* iPdd;										// the open channel's PDD, or NULL
	volatile TBool iStarted;								// the LDD has started it (frames go up)
	TBool iRefused;
	TUint32 iLost, iNotSent;
	TDfc iRxDfc;
	NTimer iRetry;
	};
static DUsbNet* TheUsbNet;

// ---- the USB thread's side

void DUsbNet::State(void* aSelf, int aPresent, int aLink, const unsigned char aMac[6])
	{
	DUsbNet& n = *(DUsbNet*)aSelf;
	memcpy(n.iMac, aMac, 6);
	n.iLink = aPresent && aLink;
	n.iPresent = aPresent;
	Kern::Printf("[usbnet] adapter %s, MAC %02x:%02x:%02x:%02x:%02x:%02x, link %s", aPresent ? "present" : "gone",
					aMac[0], aMac[1], aMac[2], aMac[3], aMac[4], aMac[5], n.iLink ? "up" : "down");
	}

void DUsbNet::Rx(void* aSelf, const unsigned char* aFrame, unsigned int aLength)
	{
	DUsbNet& n = *(DUsbNet*)aSelf;
	if (!n.iStarted || aLength > (TUint)KFrameMax)
		return;
	TFrameRing<256>::SFrame* f = n.iRx.Free();
	if (!f)
		{
		if (!(n.iLost++ & 0xFF))
			Kern::Printf("[usbnet] frames lost (receive ring full): %d", n.iLost);
		return;
		}
	memcpy(f->iData, aFrame, aLength);
	f->iLength = aLength;
	n.iRx.Put();
	n.iRxDfc.Enque();
	}

void DUsbNet::Poll(void* aSelf)
	{
	DUsbNet& n = *(DUsbNet*)aSelf;
	while (TFrameRing<64>::SFrame* f = n.iTx.First())
		{
		if (n.iLink && phe_usb_ure_tx(f->iData, f->iLength) != 0)
			break;											// its queue is full: the next pass goes on
		n.iTx.Drop();
		}
	}

// ---- the LDD's side (its own queue)

TInt DUsbNet::Send(const TDesC8& aFrame)
	{
	if (aFrame.Length() <= 0 || aFrame.Length() > KFrameMax)
		return KErrArgument;
	if (!iLink)
		return KErrNotReady;
	// The stack sends faster than USB takes the frames: it waits here, on a queue of this driver's own, instead of losing them. 20 ms is far
	// more than 64 frames take; then the adapter has a problem of its own
	TFrameRing<64>::SFrame* f = iTx.Free();
	for (TInt i = 0; !f && iLink && i < 20; ++i)
		{
		NKern::Sleep(NKern::TimerTicks(1));
		f = iTx.Free();
		}
	if (!f)
		{
		if (!(iNotSent++ & 0xFF))
			Kern::Printf("[usbnet] frames not sent (send ring full): %d", iNotSent);
		return KErrOverflow;
		}
	memcpy(f->iData, aFrame.Ptr(), aFrame.Length());
	f->iLength = aFrame.Length();
	iTx.Put();
	phe_usb_kick();
	return KErrNone;
	}

_LIT(KUsbNetPddName, "Ethernet.Usb");

class DUsbNetPdd : public DEthernet
	{
public:
	~DUsbNetPdd()
		{
		if (TheUsbNet->iPdd == this)
			{
			TheUsbNet->iStarted = EFalse;
			TheUsbNet->iPdd = NULL;
			}
		}
	virtual TInt Start()									{ TheUsbNet->iStarted = ETrue; return KErrNone; }
	virtual void Stop(TStopMode)							{ TheUsbNet->iStarted = EFalse; }
	virtual TInt ValidateConfig(const TEthernetConfigV01& aConfig) const
		{ return (aConfig.iEthSpeed == KEthSpeedUnknown || aConfig.iEthDuplex == KEthDuplexUnknown) ? KErrNotSupported : KErrNone; }
	virtual TInt Configure(TEthernetConfigV01&)				{ return KErrNone; }
	virtual void MacConfigure(TEthernetConfigV01&)			{}	// the adapter keeps its own address
	virtual void GetConfig(TEthernetConfigV01& aConfig) const
		{
		aConfig.iEthSpeed = KEthSpeed100BaseTX;				// (there is no constant for more)
		aConfig.iEthDuplex = KEthDuplexFull;
		memcpy(aConfig.iEthAddress, TheUsbNet->iMac, 6);
		}
	virtual void CheckConfig(TEthernetConfigV01&)			{}
	virtual void Caps(TDes8& aCaps) const
		{
		TEthernetCaps caps;
		aCaps.FillZ(aCaps.MaxLength());
		aCaps = caps.Left(Min(caps.Length(), aCaps.MaxLength()));
		}
	virtual TInt Send(TBuf8<KMaxEthernetPacket+32>& aBuffer)	{ return TheUsbNet->Send(aBuffer); }
	virtual TInt ReceiveFrame(TBuf8<KMaxEthernetPacket+32>& aBuffer, TBool aOkToUse)
		{
		if (!aOkToUse)
			{
			TheUsbNet->iRefused = ETrue;					// the LDD is out of buffers: RxDfcFn keeps the frame
			return KErrGeneral;
			}
		const TFrameRing<256>::SFrame* f = TheUsbNet->iRx.First();
		if (!f)
			return KErrNotReady;
		aBuffer.Copy(f->iData, Min(f->iLength, aBuffer.MaxLength()));
		return KErrNone;
		}
	virtual TInt DisableIrqs()								{ return NKern::DisableAllInterrupts(); }
	virtual void RestoreIrqs(TInt aLevel)					{ NKern::RestoreInterrupts(aLevel); }
	virtual TDfcQue* DfcQ(TInt)								{ return TheUsbNet->iQ; }
	};

void DUsbNet::RxDfcFn(TAny* aSelf)
	{
	DUsbNet& n = *(DUsbNet*)aSelf;
	for (TInt k = 0; k < 256 && n.iRx.First(); ++k)
		{
		if (n.iPdd && n.iPdd->iLdd && n.iStarted)
			{
			n.iRefused = EFalse;
			n.iPdd->ReceiveIsr();							// the LDD pulls it with ReceiveFrame()
			if (n.iRefused)
				{
				n.iRetry.OneShot(NKern::TimerTicks(1));
				return;
				}
			}
		n.iRx.Drop();
		}
	if (n.iRx.First())
		n.iRxDfc.Enque();
	}

class DUsbNetFactory : public DPhysicalDevice
	{
public:
	DUsbNetFactory()		{ iUnitsMask = 1; iVersion = TVersion(KEthernetMajorVersionNumber, KEthernetMinorVersionNumber, KEthernetBuildVersionNumber); }
	virtual TInt Install()	{ return SetName(&KUsbNetPddName); }
	virtual void GetCaps(TDes8& aDes) const
		{
		TEthernetCaps caps;
		aDes.FillZ(aDes.MaxLength());
		aDes = caps.Left(Min(caps.Length(), aDes.MaxLength()));
		}
	virtual TInt Create(DBase*& aChannel, TInt, const TDesC8*, const TVersion&)
		{
		DUsbNetPdd* p = new DUsbNetPdd;
		aChannel = p;
		if (!p)
			return KErrNoMemory;
		TheUsbNet->iPdd = p;
		return KErrNone;
		}
	virtual TInt Validate(TInt aUnit, const TDesC8*, const TVersion& aVer)
		{
		if (!Kern::QueryVersionSupported(iVersion, aVer) || aUnit != 0 || !TheUsbNet->iPresent || (TheUsbNet->iPdd && TheUsbNet->iPdd->iLdd))
			return KErrNotSupported;
		return KErrNone;
		}
	};

DPhysicalDevice* X64UsbNetPdd()								// xk_e1000.cpp hands it out when there is no card of its own
	{
	return TheUsbNet ? new DUsbNetFactory : NULL;
	}

void X64StartUsbNet()										// before the USB host starts
	{
	static phe_usb_net_sink sink = { &DUsbNet::State, &DUsbNet::Rx, &DUsbNet::Poll, 0 };
	NKern::ThreadEnterCS();
	TDynamicDfcQue* q = NULL;
	_LIT(KName, "UsbNet");
	if (Kern::DynamicDfcQCreate(q, 27, KName) == KErrNone)
		TheUsbNet = new DUsbNet(q);
	NKern::ThreadLeaveCS();
	if (!TheUsbNet)
		return;
	sink.ctx = TheUsbNet;
	phe_usb_ure_set_sink(&sink);
	}
