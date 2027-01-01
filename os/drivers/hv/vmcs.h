// Copyright The Phorepoc Authors
// SPDX-License-Identifier: EPL-2.0
// vmcs.h -- the names of Intel's VT-x: capability registers, the fields of a virtual machine control structure, the control
// bits this back end uses, the exit reasons. Numbers only.
// Provenance: basis: Intel 64 and IA-32 Architectures Software Developer's Manual, volume 3, appendices A (capability
//   registers), B (field encodings), C (exit reasons) and chapter 25 (controls). derived: new code (Phorepoc). not-read: KVM (GPL).
#ifndef __PHE_HV_VMCS_H__
#define __PHE_HV_VMCS_H__

// ---- model-specific registers
enum
	{
	EMsrTsc = 0x10, EMsrPlatformId = 0x17, EMsrApicBase = 0x1B, EMsrFeatureControl = 0x3A, EMsrSpecCtrl = 0x48, EMsrPredCmd = 0x49, EMsrBiosSignId = 0x8B, EMsrMtrrCap = 0xFE,
	EMsrArchCaps = 0x10A, EMsrFlushCmd = 0x10B,
	EMsrSysenterCs = 0x174, EMsrSysenterEsp = 0x175, EMsrSysenterEip = 0x176, EMsrMcgCap = 0x179, EMsrMcgStatus = 0x17A,
	EMsrMiscEnable = 0x1A0, EMsrMtrrFix64k = 0x250, EMsrMtrrFix16k = 0x258, EMsrMtrrFix4k = 0x268, EMsrPat = 0x277, EMsrMtrrDefType = 0x2FF,
	EMsrVmxBasic = 0x480, EMsrVmxPin = 0x481, EMsrVmxProc = 0x482, EMsrVmxExit = 0x483, EMsrVmxEntry = 0x484, EMsrVmxMisc = 0x485,
	EMsrVmxCr0Fixed0 = 0x486, EMsrVmxCr0Fixed1 = 0x487, EMsrVmxCr4Fixed0 = 0x488, EMsrVmxCr4Fixed1 = 0x489,
	EMsrVmxProc2 = 0x48B, EMsrVmxEptVpid = 0x48C, EMsrVmxTruePin = 0x48D, EMsrVmxTrueProc = 0x48E, EMsrVmxTrueExit = 0x48F, EMsrVmxTrueEntry = 0x490,
	EMsrTscDeadline = 0x6E0, EMsrX2Apic = 0x800, EMsrX2ApicLast = 0x8FF
	};
const unsigned int KMsrEfer = 0xC0000080, KMsrStar = 0xC0000081, KMsrLstar = 0xC0000082, KMsrCstar = 0xC0000083, KMsrSfmask = 0xC0000084,
	KMsrFsBase = 0xC0000100, KMsrGsBase = 0xC0000101, KMsrKernelGsBase = 0xC0000102, KMsrTscAux = 0xC0000103;

const unsigned long long KCr0Pe = 1, KCr0Mp = 2, KCr0Em = 4, KCr0Ts = 8, KCr0Et = 0x10, KCr0Ne = 0x20, KCr0Wp = 0x10000, KCr0Nw = 1ull << 29, KCr0Cd = 1ull << 30,
	KCr0Pg = 1ull << 31;
const unsigned long long KCr4Pse = 0x10, KCr4Pae = 0x20, KCr4Pge = 0x80, KCr4Vmxe = 0x2000;
const unsigned long long KEferSce = 1, KEferLme = 0x100, KEferLma = 0x400, KEferNxe = 0x800;

// ---- VMCS fields
enum
	{
	EVmVpid = 0x0000,
	EVmGuestEs = 0x0800, EVmGuestCs = 0x0802, EVmGuestSs = 0x0804, EVmGuestDs = 0x0806, EVmGuestFs = 0x0808, EVmGuestGs = 0x080A, EVmGuestLdtr = 0x080C, EVmGuestTr = 0x080E,
	EVmHostEs = 0x0C00, EVmHostCs = 0x0C02, EVmHostSs = 0x0C04, EVmHostDs = 0x0C06, EVmHostFs = 0x0C08, EVmHostGs = 0x0C0A, EVmHostTr = 0x0C0C,
	EVmMsrBitmap = 0x2004, EVmExitMsrStore = 0x2006, EVmExitMsrLoad = 0x2008, EVmEntryMsrLoad = 0x200A, EVmTscOffset = 0x2010, EVmEptp = 0x201A,
	EVmGuestPhysAddr = 0x2400,
	EVmLinkPointer = 0x2800, EVmGuestDebugCtl = 0x2802, EVmGuestPat = 0x2804, EVmGuestEfer = 0x2806, EVmGuestPdpte0 = 0x280A,
	EVmHostPat = 0x2C00, EVmHostEfer = 0x2C02,
	EVmPinControls = 0x4000, EVmProcControls = 0x4002, EVmExceptionBitmap = 0x4004, EVmPageFaultMask = 0x4006, EVmPageFaultMatch = 0x4008, EVmCr3Targets = 0x400A,
	EVmExitControls = 0x400C, EVmExitMsrStoreCount = 0x400E, EVmExitMsrLoadCount = 0x4010, EVmEntryControls = 0x4012, EVmEntryMsrLoadCount = 0x4014,
	EVmEntryIntrInfo = 0x4016, EVmEntryErrorCode = 0x4018, EVmEntryInstrLen = 0x401A, EVmProcControls2 = 0x401E,
	EVmInstructionError = 0x4400, EVmExitReason = 0x4402, EVmExitIntrInfo = 0x4404, EVmExitIntrErrorCode = 0x4406, EVmIdtInfo = 0x4408, EVmIdtErrorCode = 0x440A,
	EVmExitInstrLen = 0x440C, EVmExitInstrInfo = 0x440E,
	EVmGuestEsLimit = 0x4800, EVmGuestCsLimit = 0x4802, EVmGuestSsLimit = 0x4804, EVmGuestDsLimit = 0x4806, EVmGuestFsLimit = 0x4808, EVmGuestGsLimit = 0x480A,
	EVmGuestLdtrLimit = 0x480C, EVmGuestTrLimit = 0x480E, EVmGuestGdtrLimit = 0x4810, EVmGuestIdtrLimit = 0x4812,
	EVmGuestEsAr = 0x4814, EVmGuestCsAr = 0x4816, EVmGuestSsAr = 0x4818, EVmGuestDsAr = 0x481A, EVmGuestFsAr = 0x481C, EVmGuestGsAr = 0x481E, EVmGuestLdtrAr = 0x4820,
	EVmGuestTrAr = 0x4822,
	EVmGuestInterruptibility = 0x4824, EVmGuestActivity = 0x4826, EVmGuestSysenterCs = 0x482A, EVmPreemptionTimer = 0x482E,
	EVmHostSysenterCs = 0x4C00,
	EVmCr0Mask = 0x6000, EVmCr4Mask = 0x6002, EVmCr0Shadow = 0x6004, EVmCr4Shadow = 0x6006,
	EVmExitQualification = 0x6400, EVmGuestLinear = 0x640A,
	EVmGuestCr0 = 0x6800, EVmGuestCr3 = 0x6802, EVmGuestCr4 = 0x6804,
	EVmGuestEsBase = 0x6806, EVmGuestCsBase = 0x6808, EVmGuestSsBase = 0x680A, EVmGuestDsBase = 0x680C, EVmGuestFsBase = 0x680E, EVmGuestGsBase = 0x6810,
	EVmGuestLdtrBase = 0x6812, EVmGuestTrBase = 0x6814, EVmGuestGdtrBase = 0x6816, EVmGuestIdtrBase = 0x6818, EVmGuestDr7 = 0x681A,
	EVmGuestRsp = 0x681C, EVmGuestRip = 0x681E, EVmGuestRflags = 0x6820, EVmGuestPendingDebug = 0x6822, EVmGuestSysenterEsp = 0x6824, EVmGuestSysenterEip = 0x6826,
	EVmHostCr0 = 0x6C00, EVmHostCr3 = 0x6C02, EVmHostCr4 = 0x6C04, EVmHostFsBase = 0x6C06, EVmHostGsBase = 0x6C08, EVmHostTrBase = 0x6C0A, EVmHostGdtrBase = 0x6C0C,
	EVmHostIdtrBase = 0x6C0E, EVmHostSysenterEsp = 0x6C10, EVmHostSysenterEip = 0x6C12, EVmHostRsp = 0x6C14, EVmHostRip = 0x6C16
	};

// ---- controls
const unsigned int KPinExternal = 1u << 0, KPinNmi = 1u << 3, KPinTimer = 1u << 6;
const unsigned int KProcIntWindow = 1u << 2, KProcTscOffset = 1u << 3, KProcHlt = 1u << 7, KProcMwait = 1u << 10, KProcRdpmc = 1u << 11, KProcCr3Load = 1u << 15,
	KProcCr3Store = 1u << 16, KProcCr8Load = 1u << 19, KProcCr8Store = 1u << 20, KProcMovDr = 1u << 23, KProcIo = 1u << 24, KProcMsrBitmap = 1u << 28,
	KProcMonitor = 1u << 29, KProcSecondary = 1u << 31;
const unsigned int KProc2Ept = 1u << 1, KProc2Rdtscp = 1u << 3, KProc2Vpid = 1u << 5, KProc2Wbinvd = 1u << 6, KProc2Unrestricted = 1u << 7, KProc2Invpcid = 1u << 12;
const unsigned int KExitSaveDebug = 1u << 2, KExitHost64 = 1u << 9, KExitSavePat = 1u << 18, KExitLoadPat = 1u << 19, KExitSaveEfer = 1u << 20, KExitLoadEfer = 1u << 21;
const unsigned int KEntryLoadDebug = 1u << 2, KEntryLong = 1u << 9, KEntryLoadPat = 1u << 14, KEntryLoadEfer = 1u << 15;

// IA32_VMX_EPT_VPID_CAP
const unsigned long long KEptCapWalk4 = 1u << 6, KEptCapWb = 1u << 14, KEptCap2M = 1u << 16, KEptCapInvept = 1u << 20, KEptCapInveptSingle = 1u << 25, KEptCapInvvpid = 1ull << 32,
	KEptCapInvvpidSingle = 1ull << 41;

// interruption information (entry, exit, IDT vectoring)
const unsigned int KIntrValid = 1u << 31, KIntrHasCode = 1u << 11, KIntrExternal = 0u << 8, KIntrNmi = 2u << 8, KIntrHardException = 3u << 8, KIntrSoftInterrupt = 4u << 8,
	KIntrPrivSoftException = 5u << 8, KIntrSoftException = 6u << 8, KIntrTypeMask = 7u << 8;
// guest interruptibility
const unsigned int KBlockedBySti = 1, KBlockedByMovSs = 2, KBlockedByNmi = 8;

enum TVmxExit
	{
	EExitException = 0, EExitExternal = 1, EExitTripleFault = 2, EExitInit = 3, EExitSipi = 4, EExitIntWindow = 7, EExitNmiWindow = 8, EExitTaskSwitch = 9, EExitCpuid = 10,
	EExitGetsec = 11, EExitHlt = 12, EExitInvd = 13, EExitInvlpg = 14, EExitRdpmc = 15, EExitRdtsc = 16, EExitRsm = 17, EExitVmcall = 18, EExitVmxoff = 26, EExitVmxon = 27,
	EExitCrAccess = 28, EExitDrAccess = 29, EExitIo = 30, EExitRdmsr = 31, EExitWrmsr = 32, EExitBadGuestState = 33, EExitBadMsrLoad = 34, EExitMwait = 36, EExitMonitor = 39,
	EExitPause = 40, EExitMachineCheck = 41, EExitEptViolation = 48, EExitEptMisconfig = 49, EExitInvept = 50, EExitPreemptionTimer = 52, EExitInvvpid = 53, EExitWbinvd = 54,
	EExitXsetbv = 55
	};
const unsigned int KExitEntryFailed = 1u << 31;
#endif
