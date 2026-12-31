#include "i18n.hpp"

#include "utility.hpp"

#include <Windows.h>

#include <array>
#include <atomic>
#include <vector>

namespace bnp {
namespace {

struct Entry {
    StrId id;
    std::wstring_view zh;
    std::wstring_view en;
};

// Keep entries in the exact declaration order of StrId. validateEntries() enforces this at compile time.
constexpr std::array<Entry, static_cast<std::size_t>(StrId::Count)> kEntries{{
    {StrId::None, L"", L""},
    {StrId::StatusUnknown, L"未知", L"Unknown"},
    {StrId::LabelError, L"错误", L"Error"},
    {StrId::LabelNone, L"暂无", L"None"},
    {StrId::AgentStatusNotRunning, L"未运行", L"Not running"},
    {StrId::AgentStatusAttaching, L"正在接管", L"Attaching"},
    {StrId::AgentStatusAttached, L"已接管", L"Attached"},
    {StrId::AgentStatusUnsupported, L"不受支持", L"Unsupported"},
    {StrId::AgentStatusPaused, L"已暂停", L"Paused"},
    {StrId::AgentStatusNotRequired, L"无需处理", L"Not required"},
    {StrId::ProductStatusSkippedGlobal, L"全球版，跳过", L"Global, skipped"},
    {StrId::ProductStatusReadOnly, L"PTR/Beta，只读", L"PTR/Beta, read-only"},
    {StrId::ProductStatusSkippedUnknown, L"身份未确认，跳过", L"Unconfirmed identity, skipped"},
    {StrId::ProductStatusProtected, L"已保护", L"Protected"},
    {StrId::ProductStatusWaiting, L"已接管，等待产品状态读取", L"Attached, waiting for product status"},
    {StrId::ProductStatusPendingAgent, L"等待 Agent", L"Waiting for Agent"},
    {StrId::ProductStatusUnprotected, L"未保护", L"Unprotected"},
    {StrId::ProductStatusPaused, L"保护已暂停", L"Protection paused"},
    {StrId::ShortSkippedGlobal, L"全球版跳过", L"Global skipped"},
    {StrId::ShortReadOnly, L"只读跳过", L"Read-only"},
    {StrId::ShortSkippedUnknown, L"身份未知", L"Identity unknown"},
    {StrId::ShortWaiting, L"等待读取", L"Waiting"},
    {StrId::ShortPaused, L"已暂停", L"Paused"},
    {StrId::OverallLabelGreen, L"正常", L"Healthy"},
    {StrId::OverallLabelYellow, L"等待或警告", L"Waiting or warning"},
    {StrId::OverallLabelRed, L"未保护或错误", L"Unprotected or error"},
    {StrId::OverallLabelGray, L"保护已暂停", L"Protection paused"},
    {StrId::ProductNameUnknown, L"未知 WoW 产品", L"Unknown WoW product"},
    {StrId::KindLive, L"正式", L"LIVE"},
    {StrId::KindClassic, L"经典怀旧服", L"Classic"},
    {StrId::KindForever, L"“无限”", L"Forever"},
    {StrId::KindPTR, L"公开测试服", L"PTR"},
    {StrId::KindBeta, L"Beta测试", L"Beta"},
    {StrId::KindUnknown, L"未知", L"UNKNOWN"},
    {StrId::NameRetail, L"魔兽世界", L"World of Warcraft"},
    {StrId::NameClassic, L"魔兽世界（经典怀旧服）", L"World of Warcraft Classic"},
    {StrId::NameEra, L"旧世经典服务器", L"Classic Era"},
    {StrId::NameAnniversary, L"“燃烧的远征”周年纪念", L"Burning Crusade Anniversary"},
    {StrId::NameForever, L"《魔兽世界》：“无限”", L"WoW: Forever"},
    {StrId::NameTitan, L"泰坦重铸", L"Titan Reforged Classic"},
    {StrId::NamePTR, L"公开测试服", L"PTR"},
    {StrId::NameBeta, L"Beta测试", L"Beta"},
    {StrId::HeaderAgentStatus, L"代理状态", L"Agent Status"},
    {StrId::HeaderAgentVersion, L"版本号", L"Version"},
    {StrId::HeaderLastRefresh, L"最近刷新", L"Last Refresh"},
    {StrId::HeaderProduct, L"产品", L"Product"},
    {StrId::HeaderKind, L"类型", L"Type"},
    {StrId::HeaderRegion, L"区域", L"Region"},
    {StrId::HeaderVersion, L"版本", L"Version"},
    {StrId::HeaderStatus, L"状态", L"Status"},
    {StrId::HeroInitializing, L"正在初始化", L"Initializing"},
    {StrId::HeroInitializingSubtitle, L"正在读取运行状态。", L"Reading status…"},
    {StrId::ButtonRescan, L"重新扫描", L"Rescan"},
    {StrId::ButtonPause, L"暂停保护", L"Pause Protection"},
    {StrId::ButtonResume, L"恢复保护", L"Resume Protection"},
    {StrId::ButtonOpenLogs, L"打开日志目录", L"Open Logs"},
    {StrId::ButtonStartupOn, L"登录启动：开启", L"Launch at login: On"},
    {StrId::ButtonStartupOff, L"登录启动：关闭", L"Launch at login: Off"},
    {StrId::AccountCardTitle, L"战网账号", L"Battle.net Account"},
    {StrId::AccountSwitchButton, L"切换账号", L"Switch"},
    {StrId::AccountSwitchBusy, L"切换中…", L"Switching…"},
    {StrId::AccountSwitchAutomation, L"切换战网账号", L"Switch Battle.net account"},
    {StrId::AccountDeleteButton, L"删除所选", L"Delete"},
    {StrId::AccountDeleteTooltip, L"删除选中的已保存账号", L"Delete selected saved account"},
    {StrId::AccountCaptureButton, L"保存当前账号", L"Save Current"},
    {StrId::AccountCaptureAutomation, L"保存当前登录账号", L"Save current Battle.net account"},
    {StrId::ProductSectionTitle, L"产品保护状态", L"Product Protection"},
    {StrId::EmptyProducts, L"暂未识别到 WoW 产品", L"No WoW products detected"},
    {StrId::FooterPaused, L"保护已暂停，战网更新可能恢复官方语言限制。", L"Protection is paused. Battle.net updates may restore official locale limits."},
    {StrId::LanguageAutoLabel, L"跟随系统", L"Auto (System)"},
    {StrId::LanguageSelectorAutomation, L"界面语言", L"Interface language"},
    {StrId::AgentLine, L"Agent：{0}", L"Agent: {0}"},
    {StrId::LastRefreshTooltipUtc, L"UTC 时间：{0}", L"UTC time: {0}"},
    {StrId::RegionTooltip, L"区域：{0}", L"Region: {0}"},
    {StrId::StartupErrorPrefix, L"开机启动设置失败：", L"Launch-at-login failed: "},
    {StrId::HeroGreenTitle, L"保护正常", L"Protection active"},
    {StrId::HeroGreenSubtitle, L"目标中国客户端均已保护。", L"All target CN clients are protected."},
    {StrId::HeroYellowTitle, L"等待或警告", L"Waiting or warning"},
    {StrId::HeroYellowNotRunning, L"未检测到 Agent，启动战网后自动接管。", L"Agent not detected. Protection starts automatically when Battle.net launches."},
    {StrId::HeroYellowAttaching, L"正在接管 Agent…", L"Attaching to Agent…"},
    {StrId::HeroYellowDefault, L"部分产品等待状态读取或刷新。", L"Some products are waiting for status or refresh."},
    {StrId::HeroRedTitle, L"未保护或错误", L"Unprotected or error"},
    {StrId::HeroRedUnsupported, L"当前 Agent 版本不受支持。", L"This Agent version is not supported."},
    {StrId::HeroRedDefault, L"部分目标产品未受保护。", L"Some target products are unprotected."},
    {StrId::HeroGrayTitle, L"保护已暂停", L"Protection paused"},
    {StrId::HeroGraySubtitle, L"客户端当前使用官方语言配置。", L"Clients are using official locale settings."},
    {StrId::ProductSummaryProtected, L"已保护 {0} / {1}", L"Protected {0} / {1}"},
    {StrId::ProductSummaryTotal, L"共 {0} 个", L"Total: {0}"},
    {StrId::ProductRowsAutomationName, L"{0} 个产品", L"{0} products"},
    {StrId::AccountPrimaryLine, L"战网当前：{0}", L"Battle.net: {0}"},
    {StrId::AccountPrimaryNone, L"战网当前：未检测到", L"Battle.net: not detected"},
    {StrId::AccountPlaceholderEmpty, L"尚未保存可切换账号", L"No saved accounts"},
    {StrId::AccountPlaceholderSelect, L"选择账号", L"Select account"},
    {StrId::AccountCurrentSuffix, L"（当前）", L" (Current)"},
    {StrId::TrayStartingTip, L"BNet-Patcher - 正在启动", L"BNet-Patcher - Starting"},
    {StrId::TrayOpenWindow, L"打开状态窗口", L"Open Status Window"},
    {StrId::TrayOpenSettings, L"打开设置文件", L"Open Settings File"},
    {StrId::TrayAccountMenu, L"切换战网账号", L"Switch Battle.net Account"},
    {StrId::TrayAccountEmpty, L"（尚未保存账号）", L"(No saved accounts)"},
    {StrId::TrayCaptureCurrent, L"保存当前账号…", L"Save Current Account…"},
    {StrId::TrayStartup, L"登录 Windows 后启动", L"Launch at Windows Startup"},
    {StrId::TrayExit, L"退出", L"Exit"},
    {StrId::TrayLanguageMenu, L"界面语言", L"Language"},
    {StrId::TitleSwitchAccount, L"BNet-Patcher - 切换账号", L"BNet-Patcher - Switch Account"},
    {StrId::TitleCaptureAccount, L"BNet-Patcher - 保存当前账号", L"BNet-Patcher - Save Current Account"},
    {StrId::TitleDeleteAccount, L"BNet-Patcher - 删除已保存账号", L"BNet-Patcher - Delete Saved Account"},
    {StrId::PromptPauseConfirm, L"暂停保护后，战网更新可能恢复官方语言限制。\n确定暂停？", L"Pausing protection may let Battle.net updates restore official locale limits.\nPause protection?"},
    {StrId::MsgSettingsSaveFailedPause, L"设置保存失败，保护状态未更改。", L"Failed to save settings. Protection state was not changed."},
    {StrId::MsgSettingsSaveFailedGeneric, L"设置保存失败。", L"Failed to save settings."},
    {StrId::MsgStartupSetFailed, L"开机启动设置失败。", L"Failed to update launch-at-login."},
    {StrId::MsgStartupSaveRollback, L"设置保存失败，开机启动设置已回滚。", L"Failed to save settings. Launch-at-login change was rolled back."},
    {StrId::MsgNoAccountCredential, L"该账号尚未保存凭据，请先在战网登录并保存当前账号。", L"Credentials are not saved for this account. Sign in to Battle.net and save the current account first."},
    {StrId::PromptSwitchAccount, L"确定切换到账号 {0}？\n将关闭并重启战网客户端。", L"Switch to account {0}?\nBattle.net will be closed and restarted."},
    {StrId::MsgNoPrimaryLogin, L"未找到战网当前登录账号，请先登录并记住账号。", L"No current Battle.net account found. Sign in to Battle.net and remember the account first."},
    {StrId::PromptCaptureConfirm, L"确定保存当前战网账号凭据？\n账号：{0}", L"Save credentials for the current Battle.net account?\nAccount: {0}"},
    {StrId::PromptCaptureTagLine, L"\nBattleTag：{0}", L"\nBattleTag: {0}"},
    {StrId::PromptCaptureConfirmFooter, L"\n\n请确认已登录该账号并勾选“保持登录”。", L"\n\nMake sure you are signed in to this account with \"Stay logged in\" checked."},
    {StrId::MsgOpenPathFailed, L"无法打开请求的文件或目录。", L"Could not open the requested file or folder."},
    {StrId::MsgSelectSwitchFirst, L"请先选择要切换的账号。", L"Select an account to switch to first."},
    {StrId::MsgSelectDeleteFirst, L"请先选择要删除的已保存账号。", L"Select a saved account to delete first."},
    {StrId::PromptDeleteConfirm, L"确定删除已保存凭据：\n{0}\n\n仅删除本工具保存的快照，不影响战网当前登录。", L"Delete saved credentials:\n{0}\n\nOnly this app's saved snapshot is removed. Your current Battle.net sign-in is not affected."},
    {StrId::MsgNoWindowHandle, L"无法获取 WinUI 窗口句柄。", L"Could not obtain the WinUI window handle."},
    {StrId::MsgTrayInitFailed, L"托盘初始化失败：{0}", L"Tray initialization failed: {0}"},
    {StrId::TitleUiRunFailed, L"BNet-Patcher - 界面运行失败", L"BNet-Patcher - UI Error"},
    {StrId::MsgUiUnknownError, L"WinUI 界面发生未知错误。", L"An unknown WinUI error occurred."},
    {StrId::TitleWindowCreateFailed, L"BNet-Patcher - 窗口创建失败", L"BNet-Patcher - Window Creation Failed"},
    {StrId::MsgCommandLineParse, L"无法解析命令行参数。", L"Could not parse command-line arguments."},
    {StrId::MsgExeDirUnknown, L"无法确定程序所在目录。", L"Could not determine the program directory."},
    {StrId::MsgMutexCreateFailed, L"无法创建单实例互斥体。", L"Could not create the single-instance mutex."},
    {StrId::MsgDirNotWritable, L"程序目录不可写（{0}），请将程序移到可写目录。", L"The program directory is not writable ({0}). Move the program to a writable folder."},
    {StrId::MsgSettingsLoadFailed, L"设置加载失败：{0}", L"Failed to load settings: {0}"},
    {StrId::BootstrapFailureMessage,
        L"无法加载 Windows App SDK 1.8 Runtime（HRESULT {0}）。\r\n请手动安装 Microsoft.WindowsAppRuntime.1.8 x64（框架版本 ≥ 8000.616.304.0）后重试。\r\n只读命令行 --scan、--verify-agent 不受影响。",
        L"Unable to load the Windows App SDK 1.8 Runtime (HRESULT {0}).\r\nInstall Microsoft.WindowsAppRuntime.1.8 x64 manually (framework version 8000.616.304.0 or newer) and try again.\r\nThe read-only --scan and --verify-agent commands are not affected."},
    {StrId::TitleMissingRuntime, L"BNet-Patcher - 缺少运行时", L"BNet-Patcher - Missing Runtime"},
    {StrId::CaptureDialogTitle, L"保存当前账号", L"Save Current Account"},
    {StrId::CaptureDialogPrimary, L"保存凭据", L"Save"},
    {StrId::CaptureDialogClose, L"取消", L"Cancel"},
    {StrId::CaptureInfo, L"确认当前战网已登录的邮箱与 BattleTag，保存不会关闭战网。", L"Confirm the email and BattleTag currently signed in to Battle.net. Saving does not close Battle.net."},
    {StrId::CaptureEmailLabel, L"邮箱（可选择或输入）：", L"Email (select or type):"},
    {StrId::CaptureTagLabel, L"BattleTag：", L"BattleTag:"},
    {StrId::CaptureRefRegion, L"参考区域：{0}", L"Reference region: {0}"},
    {StrId::CaptureTagHintEmpty, L"可留空，或选择本机缓存的 BattleTag", L"Leave blank or choose a cached BattleTag"},
    {StrId::CaptureTagHintUnmatched, L"未匹配到本机缓存 BattleTag", L"No matching cached BattleTag"},
    {StrId::CaptureMatchedRegions, L"匹配区域：{0}", L"Matched regions: {0}"},
    {StrId::CaptureAliasHeader, L"备注（可选）", L"Note (optional)"},
    {StrId::CaptureAliasPlaceholder, L"如：主号、小号", L"e.g. Main, Alt"},
    {StrId::AccountStatusEmpty, L"尚未保存可切换账号，请登录战网后保存当前账号。", L"No switchable accounts saved. Sign in to Battle.net and save the current account."},
    {StrId::AccountStatusSavedCount, L"已保存 {0} 个可切换账号", L"Saved accounts: {0}"},
    {StrId::AccountStatusSwitching, L"正在关闭并重启战网客户端…", L"Closing and restarting Battle.net…"},
    {StrId::AccountMsgControllerUnavailable, L"控制器未运行，无法保存凭据。", L"The controller is not running. Credentials were not saved."},
    {StrId::AccountMsgControllerUnavailableOrBusy, L"控制器未运行或正忙，请稍后重试。", L"The controller is not running or is busy. Try again later."},
    {StrId::AccountMsgSwitchBusy, L"正在切换账号，请稍候。", L"An account switch is in progress. Please wait."},
    {StrId::AccountMsgInvalidSnapshotInput, L"账号或凭据参数无效，未保存。", L"Invalid account or credential parameters. Nothing was saved."},
    {StrId::AccountMsgIndexReadCapture, L"账号索引读取失败，未保存凭据。", L"Failed to read the account index. Credentials were not saved."},
    {StrId::AccountMsgSnapshotWriteFailed, L"凭据写入失败，请确认程序目录可写。", L"Failed to write credentials. Make sure the program directory is writable."},
    {StrId::AccountMsgSnapshotVerifyFailed, L"凭据快照写入后校验失败，已删除无效快照。", L"Credential snapshot verification failed. The invalid snapshot was removed."},
    {StrId::AccountMsgIndexWriteCapture, L"凭据已保存，但账号索引写入失败，请重试。", L"Credentials were saved, but updating the account index failed. Please try again."},
    {StrId::AccountMsgCaptured, L"已保存 {0} 的登录凭据。", L"Saved login credentials for {0}."},
    {StrId::AccountMsgInvalidAccountName, L"账号名无效，无法保存凭据。", L"Invalid account name. Credentials cannot be saved."},
    {StrId::AccountMsgTokenNotFound, L"未找到 {0} 的已保存凭据，请先在战网登录并勾选“保持登录”。", L"No saved credentials found for {0}. Sign in to Battle.net with \"Stay logged in\" checked first."},
    {StrId::AccountMsgAccountNotFound, L"未找到该账号的登录名，请使用“保存当前账号”保存。", L"Login name for this account was not found. Use \"Save Current Account\" to save it."},
    {StrId::AccountMsgConfigNotFoundCapture, L"未找到 Battle.net.config，请确认战网已运行过。", L"Battle.net.config was not found. Run Battle.net first."},
    {StrId::AccountMsgNoSavedAccounts, L"战网没有已记住的账号，请先登录并勾选记住账号。", L"Battle.net has no remembered accounts. Sign in and check Remember Account first."},
    {StrId::AccountMsgInvalidAccountId, L"账号标识无效，未删除任何文件。", L"Invalid account ID. No files were deleted."},
    {StrId::AccountMsgIndexReadDelete, L"账号索引读取失败，已取消删除。", L"Failed to read the account index. Deletion was cancelled."},
    {StrId::AccountMsgSnapshotNotFound, L"该账号不在已保存列表中（可能已删除），列表已刷新。", L"This account is not in the saved list (it may already be deleted). The list has been refreshed."},
    {StrId::AccountMsgSnapshotDeleteFailed, L"快照文件删除失败（可能被占用或目录不可写）。", L"Failed to delete the snapshot file (it may be in use or the folder may not be writable)."},
    {StrId::AccountMsgIndexWriteDelete, L"快照已删除，但索引更新失败，已刷新列表。", L"The snapshot was deleted, but updating the index failed. The list has been refreshed."},
    {StrId::AccountMsgDeleted, L"已删除 {0} 的已保存凭据。", L"Deleted saved credentials for {0}."},
    {StrId::ThisAccount, L"该账号", L"this account"},
    {StrId::AccountMsgGameRunning, L"游戏正在运行，请先退出游戏再切换账号。", L"A game is running. Exit the game before switching accounts."},
    {StrId::AccountMsgSnapshotMissing, L"该账号尚未保存有效凭据，请先登录战网并保存当前账号。", L"Valid credentials are not saved for this account. Sign in to Battle.net and save the current account first."},
    {StrId::AccountMsgConfigNotFoundSwitch, L"无法读取 Battle.net.config，已取消切换。", L"Could not read Battle.net.config. Switch was cancelled."},
    {StrId::AccountMsgTargetRegionUnknown, L"无法确认该账号的登录环境（国服/国际服），已取消切换。请在对应环境登录战网后重新保存凭据。", L"Could not confirm the login environment (CN/global) for this account. Switch cancelled. Sign in to Battle.net in the matching environment and save credentials again."},
    {StrId::AccountMsgBattleNetCloseFailed, L"战网未在规定时间内退出，已取消切换。", L"Battle.net did not exit in time. Switch was cancelled."},
    {StrId::AccountMsgConfigBackupFailed, L"战网配置备份失败，已取消切换。", L"Failed to back up the Battle.net configuration. Switch was cancelled."},
    {StrId::AccountMsgConfigWriteFailed, L"战网配置写入失败，已恢复原配置。", L"Failed to write the Battle.net configuration. The original configuration was restored."},
    {StrId::AccountMsgRegistryWriteFailed, L"凭据写入注册表失败，已回滚并取消切换。", L"Failed to write credentials to the registry. Changes were rolled back and the switch was cancelled."},
    {StrId::AccountMsgSwitchLaunchFailed, L"已切换凭据到 {0}（{1}），但战网启动失败，请手动启动。", L"Switched credentials to {0} ({1}), but Battle.net failed to start. Please start it manually."},
    {StrId::AccountMsgSwitchedCookieWarning, L"已切换到 {0}（{1}），但部分会话缓存未清理；若未自动登录请在战网确认。", L"Switched to {0} ({1}), but some session cache files could not be cleared. Check Battle.net if automatic sign-in fails."},
    {StrId::AccountMsgSwitched, L"已切换到 {0}（{1}），战网正在重启登录。", L"Switched to {0} ({1}). Battle.net is restarting to sign in."},
    {StrId::ErrUnsupportedAgentHash, L"Agent 版本不受支持", L"Unsupported Agent version"},
    {StrId::ErrInvalidAgentPe, L"Agent 文件无效", L"Invalid Agent executable"},
    {StrId::ErrAgentFileUnreadable, L"无法读取 Agent 文件", L"Cannot read Agent executable"},
    {StrId::ErrUnsupportedSignatureSchema, L"签名包格式不受支持", L"Unsupported signature pack schema"},
    {StrId::ErrInvalidSignaturePack, L"签名包无效", L"Invalid signature pack"},
    {StrId::ErrSignatureNotUnique, L"签名定位不唯一", L"Signature match is not unique"},
    {StrId::ErrLayoutMismatch, L"结构布局校验失败", L"Layout verification failed"},
    {StrId::ErrStringReferenceMismatch, L"字符串引用校验失败", L"String reference verification failed"},
    {StrId::ErrUnapprovedReconnectFallback, L"未批准的后备重连流程", L"Unapproved reconnect fallback"},
    {StrId::ErrMissingBuildInfo, L".build.info 缺失或无效", L"Missing or invalid .build.info"},
    {StrId::ErrIdentityConflict, L"产品身份信息冲突", L"Conflicting product identity"},
    {StrId::ErrRegionNotConfirmed, L"区域未确认", L"Region not confirmed"},
    {StrId::ErrUnknownProduct, L"未知产品", L"Unknown product"},
    {StrId::ErrLocaleSetUnavailable, L"官方语言集合不可用", L"Official locale set unavailable"},
    {StrId::ErrLocaleSetMismatch, L"官方语言集合不一致", L"Official locale set mismatch"},
    {StrId::ErrProcessWatcherUnavailable, L"进程监视不可用", L"Process watcher unavailable"},
    {StrId::ErrProcessQueryFailed, L"进程查询失败", L"Process query failed"},
    {StrId::ErrProcessEnumerationFailed, L"进程枚举失败", L"Process enumeration failed"},
    {StrId::ErrAgentAccessDenied, L"访问 Agent 被拒绝（权限不足）", L"Access to Agent denied (insufficient privileges)"},
    {StrId::ErrProductHookFailed, L"产品钩子失败", L"Product hook failed"},
    {StrId::ErrAgentSessionDetached, L"Agent 会话已断开", L"Agent session detached"},
    {StrId::ErrAgentSessionError, L"Agent 会话错误", L"Agent session error"},
    {StrId::ErrNativePluginError, L"原生插件错误", L"Native plugin error"},
    {StrId::ErrNativePluginReadyTimeout, L"原生插件就绪超时", L"Native plugin ready timeout"},
    {StrId::ErrNativePluginReadyFailed, L"原生插件初始化失败", L"Native plugin initialization failed"},
    {StrId::ErrNativeAgentOpenFailed, L"无法打开 Agent 进程", L"Failed to open Agent process"},
    {StrId::ErrNativeAgentNotX86, L"目标 Agent 不是 x86", L"Target Agent is not x86"},
    {StrId::ErrTargetValidationFailed, L"目标语言集合校验失败", L"Target locale set validation failed"},
    {StrId::ErrProtectedSetInvalid, L"语言向量布局无效", L"Invalid locale vector layout"},
    {StrId::ErrSupportedVectorEmpty, L"官方支持语言集合为空", L"Supported locale set is empty"},
    {StrId::ErrEmptyProductConfiguration, L"产品配置为空", L"Product configuration is empty"},
    {StrId::ErrUnexpectedProductDisplaySource, L"非预期的语言来源对象", L"Unexpected locale source object"},
    {StrId::ErrNativeConfigInvalid, L"原生配置无效", L"Invalid native configuration"},
    {StrId::ErrRuntimePrologueMismatch, L"函数序言校验失败", L"Function prologue mismatch"},
    {StrId::ErrHookDetachFailed, L"钩子卸载失败", L"Hook detach failed"},
    {StrId::ErrHookDrainTimeout, L"等待活动钩子调用结束超时", L"Timeout draining active hook calls"},
}};

constexpr bool validateEntries() {
    for (std::size_t i = 0; i < kEntries.size(); ++i) {
        if (kEntries[i].id != static_cast<StrId>(i)) return false;
        if (i > 0 && (kEntries[i].zh.empty() || kEntries[i].en.empty())) return false;
    }
    return true;
}

static_assert(validateEntries(), "Every StrId must appear once in order with both zh-CN and en-US text");

UiLanguage detectSystemLanguage() {
    const LANGID uiLang = GetUserDefaultUILanguage();
    return PRIMARYLANGID(uiLang) == LANG_CHINESE ? UiLanguage::ZhCN : UiLanguage::EnUS;
}

std::atomic<int> g_activeLanguage{static_cast<int>(detectSystemLanguage())};

std::wstring formatPattern(std::wstring_view pattern, const std::vector<std::wstring>& values) {
    std::wstring out;
    out.reserve(pattern.size() + 32);
    for (std::size_t i = 0; i < pattern.size();) {
        if (pattern[i] != L'{') {
            out.push_back(pattern[i++]);
            continue;
        }
        std::size_t j = i + 1;
        std::size_t index = 0;
        bool hasDigit = false;
        while (j < pattern.size() && pattern[j] >= L'0' && pattern[j] <= L'9') {
            hasDigit = true;
            index = index * 10 + static_cast<std::size_t>(pattern[j] - L'0');
            ++j;
        }
        if (hasDigit && j < pattern.size() && pattern[j] == L'}' && index < values.size()) {
            out.append(values[index]);
            i = j + 1;
        } else {
            out.push_back(pattern[i++]);
        }
    }
    return out;
}

} // namespace

std::string normalizeUiLanguagePreference(std::string_view preference) {
    if (iequals(preference, "zh-CN") || iequals(preference, "zh")) return "zh-CN";
    if (iequals(preference, "en-US") || iequals(preference, "en")) return "en-US";
    return "auto";
}

UiLanguage resolveUiLanguage(std::string_view preference) {
    const std::string normalized = normalizeUiLanguagePreference(preference);
    if (normalized == "zh-CN") return UiLanguage::ZhCN;
    if (normalized == "en-US") return UiLanguage::EnUS;

    wchar_t envBuffer[32]{};
    const DWORD envLen = GetEnvironmentVariableW(L"BNP_UI_LANGUAGE", envBuffer,
        static_cast<DWORD>(std::size(envBuffer)));
    if (envLen > 0 && envLen < std::size(envBuffer)) {
        const std::string envPref = normalizeUiLanguagePreference(narrow(std::wstring_view(envBuffer, envLen)));
        if (envPref == "zh-CN") return UiLanguage::ZhCN;
        if (envPref == "en-US") return UiLanguage::EnUS;
    }

    return detectSystemLanguage();
}

UiLanguage activeUiLanguage() {
    return static_cast<UiLanguage>(g_activeLanguage.load(std::memory_order_relaxed));
}

void setActiveUiLanguage(UiLanguage language) {
    g_activeLanguage.store(static_cast<int>(language), std::memory_order_relaxed);
}

std::wstring_view trView(StrId id) {
    const auto index = static_cast<std::size_t>(id);
    if (index >= kEntries.size()) return L"";
    return activeUiLanguage() == UiLanguage::ZhCN ? kEntries[index].zh : kEntries[index].en;
}

std::wstring tr(StrId id) {
    return std::wstring(trView(id));
}

std::wstring trFormat(StrId id, std::initializer_list<std::wstring> args) {
    return formatPattern(trView(id), std::vector<std::wstring>(args.begin(), args.end()));
}

std::string trUtf8(StrId id) {
    return narrow(trView(id));
}

std::string trFormatUtf8(StrId id, std::initializer_list<std::string> args) {
    std::vector<std::wstring> wideArgs;
    wideArgs.reserve(args.size());
    for (const auto& arg : args) wideArgs.push_back(widen(arg));
    return narrow(formatPattern(trView(id), wideArgs));
}

} // namespace bnp
