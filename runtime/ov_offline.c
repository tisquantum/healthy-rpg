// Offline answers for the online and accessory services an SDK 9.3 game (Ring Fit Adventure) calls and TotK never did:
// nn::nifm, friends, bcat, notification, ldn, socket, nsd, ssl, the account's network service account, err, irsensor
// and hidbus. Nothing here talks to a Horizon service. The console reports no network, no Nintendo Account link, no
// IR camera and no device on the Joy-Con rail; the game takes its own offline paths from there.
//
// Stub rule, as in ov_system.c: initialisation succeeds, queries report "absent", requests that would need the
// service fail with that module's result. The descriptions of those results are chosen here, not taken from a
// console: the game only tells success from failure. Calls not listed reach the IPC layer and stop with a named
// fatal (sm: service ... is not implemented), which shows the next one to answer.
//
// hidbus and irsensor are placeholders until the Ring-Con and heart-rate support replace them.
#include <string.h>

#include "host.h"

#define R(module, desc) ((uint32_t)(module) | (uint32_t)(desc) << 9)
#define NIFM_R_OFFLINE R(110, 3400)
#define FRIENDS_R_OFFLINE R(121, 3000)
#define NOTIFICATION_R_UNAVAILABLE R(173, 100)
#define LDN_R_UNAVAILABLE R(203, 32)
#define SOCKET_R_UNAVAILABLE R(27, 1)
#define NSD_R_OFFLINE R(141, 1)
#define SSL_R_UNAVAILABLE R(123, 1)
#define ACCOUNT_R_NSA_UNAVAILABLE R(124, 3000)
#define IRSENSOR_R_UNCONNECTED R(205, 110)
#define HIDBUS_R_NO_DEVICE R(11, 1)

#define IR_CAMERA_UNCONNECTED 2   // nn::irsensor::IrCameraStatus: Available 0, Unsupported 1, Unconnected 2

static void ov_none(Cpu *c) { (void)c; }
static void ov_ok(Cpu *c) { ret_x(c, 0); }
static void ov_false(Cpu *c) { ret_x(c, 0); }
#define FAIL(name, result) static void name(Cpu *c) { ret_x(c, result); }
FAIL(ov_nifm_offline, NIFM_R_OFFLINE)
FAIL(ov_friends_offline, FRIENDS_R_OFFLINE)
FAIL(ov_notification_unavailable, NOTIFICATION_R_UNAVAILABLE)
FAIL(ov_ldn_unavailable, LDN_R_UNAVAILABLE)
FAIL(ov_socket_unavailable, SOCKET_R_UNAVAILABLE)
FAIL(ov_nsd_offline, NSD_R_OFFLINE)
FAIL(ov_ssl_unavailable, SSL_R_UNAVAILABLE)
FAIL(ov_nsa_unavailable, ACCOUNT_R_NSA_UNAVAILABLE)
FAIL(ov_ir_unconnected, IRSENSOR_R_UNCONNECTED)
FAIL(ov_hidbus_no_device, HIDBUS_R_NO_DEVICE)

// ==== nnssl / nnsocket C API: libcurl in main reaches SSL and sockets through it. The SSL library initialises (curl's
// global setup needs it) and every connection fails at its socket, with the network down.
#define SOCKET_ENETDOWN 50   // nn::socket errno values follow the BSD numbering

// int nnsocketSocket(int domain, int type, int protocol): -1, errno ENETDOWN
static void ov_socket_none(Cpu *c) { ret_x(c, (uint64_t)-1); }
// int nnsocketGetLastErrno()
static void ov_socket_errno(Cpu *c) { ret_x(c, SOCKET_ENETDOWN); }
// struct hostent *nnsocketGetHostByNameWithOptions(const char *name, ...): no resolver
static void ov_socket_no_host(Cpu *c) { ret_x(c, 0); }

// ==== nn::friends
// Result GetFriendList(int *count, Friend *out, const Uid &, int offset, int max, const FriendFilter &): no friends
static void ov_friend_list(Cpu *c) {
    int32_t *count = arg_p(c, 0);
    if (count) *count = 0;
    ret_x(c, 0);
}

// ==== nn::account network service account
// Result IsNetworkServiceAccountAvailable(bool *out, const UserHandle &): the local user has no Nintendo Account
static void ov_nsa_available(Cpu *c) {
    uint8_t *out = arg_p(c, 0);
    if (out) *out = 0;
    ret_x(c, 0);
}

// ==== nn::err: the error applet. The host has none; the message goes to the log and the game goes on as after the
// player closed it.
// void ShowError(ErrorCode): ErrorCode {u32 category, u32 number} arrives packed in x0
static void ov_show_error_code(Cpu *c) {
    uint64_t v = arg_x(c, 0);
    rt_log("err: the game shows error %04u-%04u", (unsigned)(uint32_t)v, (unsigned)(v >> 32));
}

// void ShowError(const ErrorResultVariant &)
static void ov_show_error_variant(Cpu *c) {
    const uint32_t *v = arg_p(c, 0);
    if (v) rt_log("err: the game shows an error (variant words %#x %#x %#x)", v[0], v[1], v[2]);
}

// ==== nn::irsensor: no IR camera
// IrCameraStatus GetIrCameraStatus(const IrCameraHandle &)
static void ov_ir_status(Cpu *c) { ret_x(c, IR_CAMERA_UNCONNECTED); }

// Result CheckFirmwareUpdateNecessity(bool *out, const IrCameraHandle &)
static void ov_ir_fw_check(Cpu *c) {
    uint8_t *out = arg_p(c, 0);
    if (out) *out = 0;
    ret_x(c, 0);
}

// ==== nn::hidbus: nothing on the rail
// bool GetBusHandle(BusHandle *out, const uint32_t &npad_id, BusType): false, no bus to talk to
static void ov_hidbus_handle(Cpu *c) { ret_x(c, 0); }

HOST_OVERRIDE("_ZN2nn4nifm10InitializeEv", ov_ok);
HOST_OVERRIDE("_ZN2nn4nifm18IsNetworkAvailableEv", ov_false);
HOST_OVERRIDE("_ZN2nn4nifm19SetLocalNetworkModeEb", ov_none);
HOST_OVERRIDE("_ZN2nn4nifm27SubmitNetworkRequestAndWaitEv", ov_none);
HOST_OVERRIDE("_ZN2nn4nifm22GetCurrentIpConfigInfoEP7in_addrS2_S2_S2_S2_", ov_nifm_offline);
HOST_OVERRIDE("_ZN2nn4nifm22GetCurrentProxySettingEPNS0_12ProxySettingE", ov_nifm_offline);
HOST_OVERRIDE("_ZN2nn4nifm26GetCurrentPrimaryIpAddressEP7in_addr", ov_nifm_offline);
HOST_OVERRIDE("_ZN2nn4nifm31HandleNetworkRequestErrorResultEv", ov_nifm_offline);

HOST_OVERRIDE("_ZN2nn7friends10InitializeEv", ov_ok);
HOST_OVERRIDE("_ZN2nn7friends12SetAllocatorEPFPvmEPFvS1_mE", ov_none);
HOST_OVERRIDE("_ZN2nn7friends13GetFriendListEPiPNS0_6FriendERKNS_7account3UidEiiRKNS0_12FriendFilterE", ov_friend_list);
HOST_OVERRIDE("_ZN2nn7friends14AddPlayHistoryERKNS_7account3UidERKNS0_26PlayHistoryRegistrationKeyERKNS0_"
              "15InAppScreenNameESA_", ov_ok);
HOST_OVERRIDE("_ZN2nn7friends14GetProfileListEPNS0_12AsyncContextEPNS0_7ProfileERKNS_7account3UidEPKNS5_"
              "23NetworkServiceAccountIdEi", ov_friends_offline);
HOST_OVERRIDE("_ZN2nn7friends29GetPlayHistoryRegistrationKeyEPNS0_26PlayHistoryRegistrationKeyERKNS_7account3UidEb",
              ov_friends_offline);

HOST_OVERRIDE("_ZN2nn4bcat10InitializeEv", ov_ok);
HOST_OVERRIDE("_ZN2nn5prepo10InitializeEv", ov_ok);

// Alarm reminders live in the Switch's notification service; there are none and none can be set.
HOST_OVERRIDE("_ZN2nn12notification17ListAlarmSettingsEPNS0_12AlarmSettingEi", ov_false);   // int: 0 alarms
HOST_OVERRIDE("_ZN2nn12notification18DeleteAlarmSettingENS0_14AlarmSettingIdE", ov_ok);
HOST_OVERRIDE("_ZN2nn12notification18UpdateAlarmSettingERKNS0_12AlarmSettingEPKvm", ov_notification_unavailable);
HOST_OVERRIDE("_ZN2nn12notification20RegisterAlarmSettingEPNS0_14AlarmSettingIdERKNS0_12AlarmSettingEPKvm",
              ov_notification_unavailable);
HOST_OVERRIDE("_ZN2nn12notification24LoadApplicationParameterEPvmNS0_14AlarmSettingIdE", ov_notification_unavailable);

HOST_OVERRIDE("_ZN2nn3ldn10InitializeEv", ov_ldn_unavailable);
HOST_OVERRIDE("_ZN2nn3ldn8FinalizeEv", ov_none);
HOST_OVERRIDE("_ZN2nn3ldn8GetStateEv", ov_false);   // State None
HOST_OVERRIDE("_ZN2nn6socket10InitializeEPvmmi", ov_socket_unavailable);
HOST_OVERRIDE("_ZN2nn6socket8FinalizeEv", ov_ok);
HOST_OVERRIDE("nnsslInitialize", ov_ok);
HOST_OVERRIDE("nnsslFinalize", ov_ok);
HOST_OVERRIDE("nnsocketSocket", ov_socket_none);
HOST_OVERRIDE("nnsocketGetLastErrno", ov_socket_errno);
HOST_OVERRIDE("nnsocketGetHostByNameWithOptions", ov_socket_no_host);
HOST_OVERRIDE("_ZN2nn3nsd9ResolveExEPNS0_4FqdnERKS1_", ov_nsd_offline);
HOST_OVERRIDE("_ZN2nn3ssl7Context6CreateENS1_10SslVersionE", ov_ssl_unavailable);

HOST_OVERRIDE("_ZN2nn7account32IsNetworkServiceAccountAvailableEPbRKNS0_10UserHandleE", ov_nsa_available);
HOST_OVERRIDE("_ZN2nn7account36EnsureNetworkServiceAccountAvailableERKNS0_10UserHandleE", ov_nsa_unavailable);
HOST_OVERRIDE("_ZN2nn7account26GetNetworkServiceAccountIdEPNS0_23NetworkServiceAccountIdERKNS0_10UserHandleE",
              ov_nsa_unavailable);
HOST_OVERRIDE("_ZN2nn7account37LoadNetworkServiceAccountIdTokenCacheEPmPcmRKNS0_10UserHandleE", ov_nsa_unavailable);
HOST_OVERRIDE("_ZN2nn7account44EnsureNetworkServiceAccountIdTokenCacheAsyncEPNS0_12AsyncContextERKNS0_10UserHandleE",
              ov_nsa_unavailable);
HOST_OVERRIDE("_ZN2nn7account16LoadProfileImageEPmPvmRKNS0_3UidE", ov_nsa_unavailable);
HOST_OVERRIDE("_ZN2nn7account15ShowUserCreatorEv", ov_none);

// The profanity filter reads the system's word list from a system data archive (fsp-srv), which the host does not
// have. The game imports only the constructor, Initialize and the destructor, never a check: Initialize succeeds
// without a mount, and the destructor, whose Finalize would unmount it, does nothing.
HOST_OVERRIDE("_ZN2nn3ngc15ProfanityFilter10InitializeEPvm", ov_ok);
HOST_OVERRIDE("_ZN2nn3ngc15ProfanityFilterD1Ev", ov_none);

HOST_OVERRIDE("_ZN2nn3err9ShowErrorENS0_9ErrorCodeE", ov_show_error_code);
HOST_OVERRIDE("_ZN2nn3err9ShowErrorERKNS0_18ErrorResultVariantE", ov_show_error_variant);
HOST_OVERRIDE("_ZN2nn2oe31EnterExitRequestHandlingSectionEv", ov_none);
HOST_OVERRIDE("_ZN2nn2oe31LeaveExitRequestHandlingSectionEv", ov_none);
HOST_OVERRIDE("_ZN2nn2pl21RequestSharedFontLoadENS0_14SharedFontTypeE", ov_none);

HOST_OVERRIDE("_ZN2nn8irsensor10InitializeERKNS0_14IrCameraHandleE", ov_none);
HOST_OVERRIDE("_ZN2nn8irsensor8FinalizeERKNS0_14IrCameraHandleE", ov_none);
HOST_OVERRIDE("_ZN2nn8irsensor17GetIrCameraStatusERKNS0_14IrCameraHandleE", ov_ir_status);
HOST_OVERRIDE("_ZN2nn8irsensor28CheckFirmwareUpdateNecessityEPbRKNS0_14IrCameraHandleE", ov_ir_fw_check);
HOST_OVERRIDE("_ZN2nn8irsensor15RunHandAnalysisERKNS0_14IrCameraHandleERKNS0_18HandAnalysisConfigE", ov_ir_unconnected);
HOST_OVERRIDE("_ZN2nn8irsensor18StopImageProcessorERKNS0_14IrCameraHandleE", ov_ok);
HOST_OVERRIDE("_ZN2nn8irsensor28GetTeraPluginProcessorStatesEPNS0_24TeraPluginProcessorStateEPiiljiRKNS0_"
              "14IrCameraHandleE", ov_ir_unconnected);

HOST_OVERRIDE("_ZN2nn6hidbus12GetBusHandleEPNS0_9BusHandleERKjNS0_7BusTypeE", ov_hidbus_handle);
HOST_OVERRIDE("_ZN2nn6hidbus10InitializeERKNS0_9BusHandleE", ov_hidbus_no_device);
HOST_OVERRIDE("_ZN2nn6hidbus8FinalizeERKNS0_9BusHandleE", ov_ok);
HOST_OVERRIDE("_ZN2nn6hidbus20EnableExternalDeviceEbjRKNS0_9BusHandleE", ov_hidbus_no_device);
HOST_OVERRIDE("_ZN2nn6hidbus14SendAndReceiveEPmPvmRKNS0_9BusHandleEPKvm", ov_hidbus_no_device);
HOST_OVERRIDE("_ZN2nn6hidbus27EnableJoyPollingReceiveModeERKNS0_9BusHandleEPKvmPvmNS0_14JoyPollingModeE",
              ov_hidbus_no_device);
HOST_OVERRIDE("_ZN2nn6hidbus28DisableJoyPollingReceiveModeERKNS0_9BusHandleE", ov_ok);
HOST_OVERRIDE("_ZN2nn6hidbus25GetJoyPollingReceivedDataEPNS0_22JoyPollingReceivedDataERKNS0_9BusHandleE",
              ov_hidbus_no_device);
HOST_OVERRIDE("_ZN2nn6hidbus25GetJoyPollingReceivedDataEPNS0_22JoyPollingReceivedDataEiRKNS0_9BusHandleE",
              ov_hidbus_no_device);
