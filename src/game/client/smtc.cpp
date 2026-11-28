#include "smtc.h"

#include <base/time.h>
#include <base/str.h>

#ifdef _WIN32

// C++/WinRT generated headers (Windows.Media.Control and dependencies)
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>

#include <objbase.h>
#include <mutex>
#include <string>
#include <thread>
#include <atomic>

using namespace winrt;
using namespace Windows::Media::Control;

static char g_SmtcDiag[256] = "smtc:init";

const char *SmtcGetDiag()
{
	return g_SmtcDiag;
}

static bool ContainsNoCase(const std::wstring &Hay, const wchar_t *Needle)
{
	std::wstring H = Hay;
	std::wstring N(Needle);
	for(auto &C : H)
		C = towlower(C);
	for(auto &C : N)
		C = towlower(C);
	return H.find(N) != std::wstring::npos;
}

/** std::wstring（UTF-16）转 UTF-8，写进 pOut；失败的字符按 '?' 处理。 */
static void WideToUtf8(const std::wstring &W, char *pOut, size_t OutSize)
{
	if(!pOut || OutSize == 0)
		return;
	pOut[0] = 0;
	if(W.empty())
		return;
	const int Written = WideCharToMultiByte(CP_UTF8, 0, W.c_str(), (int)W.size(), pOut, (int)OutSize - 1, nullptr, nullptr);
	if(Written > 0)
		pOut[Written < (int)OutSize ? Written : (int)OutSize - 1] = 0;
	else
		pOut[0] = 0;
}

namespace
{
	// 一次刷新至少间隔 500ms：WinRT 的 RequestAsync().get() 是阻塞调用，
	// 每帧都做会把渲染卡住；播放器进度在两次刷新之间由调用方插值。
	constexpr long long REFRESH_INTERVAL_MS = 500;
	// 歌名/歌手走 GetMediaPropertiesAsync，比播放状态更贵，慢一点刷。
	constexpr long long MEDIA_PROPS_INTERVAL_MS = 2000;

	struct SState
	{
		SSmtcPlayback m_Playback;
		long long m_LastRefreshMs = 0;
		long long m_LastMediaPropsMs = 0;
		GlobalSystemMediaTransportControlsSession m_Session{nullptr};
		GlobalSystemMediaTransportControlsSessionManager m_Manager{nullptr};
		long long m_LastManagerMs = 0;
	};

	SState g_State;
	std::once_flag g_ApartmentInit;

	long long NowMs()
	{
		// time_freq() 是每秒的计数单位，换算成毫秒。
		return (long long)(time_get() * 1000.0 / (double)time_freq());
	}

	void InitApartmentOnce()
	{
		// Only use WinRT's apartment init. A separate CoInitializeEx with a different
		// model corrupts COM and crashes. If COM is already initialized, ignore the throw.
		std::call_once(g_ApartmentInit, []() {
			try
			{
				init_apartment(apartment_type::multi_threaded);
			}
			catch(...)
			{
			}
		});
	}

	/** 缓存管理器：掉线/关闭后管理器会失效，所以最多 5 秒重取一次。 */
	GlobalSystemMediaTransportControlsSessionManager GetManager(long long Now)
	{
		if(g_State.m_Manager && Now - g_State.m_LastManagerMs < 5000)
			return g_State.m_Manager;

		g_State.m_Manager = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
		g_State.m_LastManagerMs = Now;
		return g_State.m_Manager;
	}

	static std::atomic<int> g_PreferSource{0}; // 0=自动 1=网易云 2=QQ音乐，由上面的接口写入

	/**
	 * 在全部媒体会话里挑一个用来跟进度的：
	 * 0. 用户手动指定了播放器（网易 / QQ）就优先找它，两个播放器同时开着也不会跟错；
	 * 1. 否则优先「上报了完整时间轴且正在播放」的会话（QQ音乐 / 汽水 / Spotify 都属于这类，
	 *    它们会把 Position + EndTime 交给系统，精度是毫秒级）；
	 * 2. 其次是有时间轴但暂停的；
	 * 3. 都没有才退回网易云自己的会话（网易云原生 SMTC 只有歌名歌手，位置恒为 0）。
	 */
	GlobalSystemMediaTransportControlsSession PickSession(GlobalSystemMediaTransportControlsSessionManager Manager, long long Now)
	{
		int SessionCount = 0;
		GlobalSystemMediaTransportControlsSession Chosen{nullptr};
		GlobalSystemMediaTransportControlsSession ChosenPlayback{nullptr};
		GlobalSystemMediaTransportControlsSession ChosenPaused{nullptr};
		GlobalSystemMediaTransportControlsSession Netease{nullptr};
		GlobalSystemMediaTransportControlsSession Preferred{nullptr};
		std::wstring ChosenApp;

		for(auto const &S : Manager.GetSessions())
		{
			SessionCount++;
			std::wstring AppId(S.SourceAppUserModelId().c_str());
			const bool IsNetease = ContainsNoCase(AppId, L"cloudmusic") || ContainsNoCase(AppId, L"netease");
			const bool IsQQMusic = ContainsNoCase(AppId, L"qqmusic");
			if(IsNetease && !Netease)
				Netease = S;
			if(!Preferred && ((g_PreferSource == 1 && IsNetease) || (g_PreferSource == 2 && IsQQMusic)))
				Preferred = S;

			try
			{
				auto Timeline = S.GetTimelineProperties();
				const int64_t DurMs = (int64_t)((Timeline.EndTime() - Timeline.StartTime()).count() / 10000);
				if(DurMs > 0)
				{
					const bool Playing = S.GetPlaybackInfo().PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
					if(Playing && !ChosenPlayback)
					{
						ChosenPlayback = S;
						ChosenApp = AppId;
					}
					else if(!Playing && !ChosenPaused)
					{
						ChosenPaused = S;
						if(ChosenApp.empty())
							ChosenApp = AppId;
					}
				}
			}
			catch(...)
			{
			}
		}

		Chosen = Preferred ? Preferred : (ChosenPlayback ? ChosenPlayback : (ChosenPaused ? ChosenPaused : Netease));
		if(!Chosen)
		{
			snprintf(g_SmtcDiag, sizeof(g_SmtcDiag), "smtc: no session (%d sessions)", SessionCount);
			g_State.m_Session = nullptr;
			g_State.m_Playback.m_Valid = false;
			return nullptr;
		}
		if(Chosen != ChosenPlayback && Chosen != ChosenPaused)
		{
			ChosenApp.assign(Chosen.SourceAppUserModelId().c_str());
			g_State.m_Playback.m_HasPosition = false; // 只有歌名歌手的情况由 Refresh 再判一次
		}
		WideToUtf8(ChosenApp, g_State.m_Playback.m_aSource, sizeof(g_State.m_Playback.m_aSource));

		// 会话换了（比如换播放器 / 播放器重启）就立刻刷新媒体属性
		if(g_State.m_Session != Chosen)
		{
			g_State.m_Session = Chosen;
			g_State.m_LastMediaPropsMs = 0;
		}

		if(Now - g_State.m_LastMediaPropsMs >= MEDIA_PROPS_INTERVAL_MS)
		{
			g_State.m_LastMediaPropsMs = Now;
			try
			{
				auto Props = Chosen.TryGetMediaPropertiesAsync().get();
				if(Props)
				{
					WideToUtf8(std::wstring(Props.Title().c_str()), g_State.m_Playback.m_aTitle, sizeof(g_State.m_Playback.m_aTitle));
					WideToUtf8(std::wstring(Props.Artist().c_str()), g_State.m_Playback.m_aArtist, sizeof(g_State.m_Playback.m_aArtist));
				}
			}
			catch(...)
			{
				// 拿不到媒体属性不算致命：窗口标题还能兜底
			}
		}
		return Chosen;
	}

	// ---- 后台线程 + 双缓冲快照 ----
	// WinRT 的 RequestAsync().get() 是阻塞调用，放在渲染线程里做，播放器卡一下
	// 游戏就掉一帧。改成后台线程每 500ms 刷一次，渲染线程只读一份快照。
	void Refresh(long long Now);

	SSmtcPlayback g_aPub[2];
	std::atomic<int> g_PubIdx{0};
	std::atomic<bool> g_bForceRefresh{false};

	void Publish()
	{
		const int Cur = g_PubIdx.load(std::memory_order_relaxed);
		const int Next = Cur ^ 1;
		g_aPub[Next] = g_State.m_Playback;
		g_PubIdx.store(Next, std::memory_order_release);
	}

	void SmtcWorker()
	{
		// WinRT 对象只在后台线程里用，apartment 也在这里初始化
		try
		{
			init_apartment(apartment_type::multi_threaded);
		}
		catch(...)
		{
		}
		while(true)
		{
			if(g_bForceRefresh.exchange(false))
				g_State.m_LastRefreshMs = 0;
			const long long Now = NowMs();
			if(Now - g_State.m_LastRefreshMs >= REFRESH_INTERVAL_MS)
			{
				try
				{
					Refresh(Now);
				}
				catch(...)
				{
					snprintf(g_SmtcDiag, sizeof(g_SmtcDiag), "smtc: exception");
					g_State.m_Playback.m_Valid = false;
				}
				Publish();
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	}

	void EnsureWorker()
	{
		static std::once_flag s_Once;
		std::call_once(s_Once, []() {
			std::thread([]() { SmtcWorker(); }).detach();
		});
	}
	void Refresh(long long Now)
	{
		InitApartmentOnce();
		g_State.m_LastRefreshMs = Now;

		auto Manager = GetManager(Now);
		if(!Manager)
		{
			snprintf(g_SmtcDiag, sizeof(g_SmtcDiag), "smtc: no manager");
			return;
		}

		auto Session = PickSession(Manager, Now);
		if(!Session)
			return;

		auto Info = Session.GetPlaybackInfo();
		const bool Playing = (Info.PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing);

		auto Timeline = Session.GetTimelineProperties();
		const auto Pos = Timeline.Position();
		const auto Start = Timeline.StartTime();
		const auto End = Timeline.EndTime();

		int64_t PositionMs = (int64_t)(Pos.count() / 10000); // 100ns -> ms
		const int64_t DurationMs = (int64_t)((End - Start).count() / 10000);

		// 网易云原生的 SMTC 只上报歌名/歌手，EndTime 与 StartTime 相等、Position 恒为 0。
		// 这种情况不能当成「播到 0 秒」，否则每秒都会把进度重置回开头。
		const bool HasPosition = DurationMs > 0 || PositionMs > 0;

		// SMTC 给的 Position 是「Timeline 上次更新的那一刻」的位置。
		// 装了 InfLink 这类插件后它每秒更新一次，但如果只读 Position，
		// 播放中的进度会固定落后最多一个更新周期；所以按距上次更新的时间补上。
		if(HasPosition && Playing)
		{
			const auto LastUpdated = Timeline.LastUpdatedTime();
			const int64_t SinceUpdateMs = (int64_t)((winrt::clock::now() - LastUpdated).count() / 10000);
			if(SinceUpdateMs > 0 && SinceUpdateMs < 5000)
				PositionMs += SinceUpdateMs;
		}
		if(PositionMs < 0)
			PositionMs = 0;
		if(DurationMs > 0 && PositionMs > DurationMs)
			PositionMs = DurationMs;

		g_State.m_Playback.m_Playing = Playing;
		g_State.m_Playback.m_HasPosition = HasPosition;
		g_State.m_Playback.m_PositionMs = PositionMs;
		g_State.m_Playback.m_DurationMs = DurationMs;
		g_State.m_Playback.m_ReadTime = time_get();
		g_State.m_Playback.m_Valid = true;

		snprintf(g_SmtcDiag, sizeof(g_SmtcDiag), "smtc %.40s pos=%lld dur=%lld play=%d",
			g_State.m_Playback.m_aSource, g_State.m_Playback.m_PositionMs, g_State.m_Playback.m_DurationMs, Playing ? 1 : 0);
	}
}

void SmtcSetPreferredSource(int Mode)
{
	if(g_PreferSource != Mode)
	{
		g_PreferSource = Mode;
		// 只立个旗子，真正的会话重建交给后台线程去做，别在渲染线程里动 WinRT 对象
		g_bForceRefresh.store(true);
		g_State.m_LastMediaPropsMs = 0;
		g_State.m_Session = nullptr;
	}
}

const SSmtcPlayback *SmtcGetPlayback()
{
	// 渲染线程只读快照，不碰 WinRT（WinRT 的阻塞调用全在后台线程里）
	EnsureWorker();
	return &g_aPub[g_PubIdx.load(std::memory_order_acquire)];
}

#else

static SSmtcPlayback g_Playback;

void SmtcSetPreferredSource(int Mode)
{
	(void)Mode;
}

const SSmtcPlayback *SmtcGetPlayback()
{
	return &g_Playback;
}

const char *SmtcGetDiag()
{
	return "smtc: unsupported";
}

#endif
