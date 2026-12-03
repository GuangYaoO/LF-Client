#include "music_ocr.h"

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdint>

#ifdef _WIN32

// 这个工程全局带了 NOGDI（为了避开 wingdi.h 里那个 ERROR 宏），
// 但抓窗口像素离不开 GDI 的 DIB，所以这里单独把 wingdi.h 放进来再把 ERROR 去掉。
#ifdef NOGDI
#undef NOGDI
#endif
#include <windows.h>
#include <wingdi.h>
#ifdef ERROR
#undef ERROR
#endif
#include <objbase.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Globalization.h>
#include <winrt/Windows.Graphics.Imaging.h>
#include <winrt/Windows.Media.Ocr.h>
#include <winrt/Windows.Security.Cryptography.h>

using namespace winrt;
using namespace Windows::Media::Ocr;
using namespace Windows::Graphics::Imaging;
using namespace Windows::Globalization;
using namespace Windows::Storage::Streams;
using namespace Windows::Security::Cryptography;

static std::atomic<bool> g_Running{false};
static std::atomic<bool> g_Want{false};
static std::atomic<bool> g_HasNew{false};
static std::mutex g_Mutex;
static SMusicOcrSnapshot g_Snapshot;
static std::thread g_Thread;

// 网易云主窗口的窗口类和进程名
static const wchar_t *s_pNeteaseClass = L"OrpheusBrowserHost";

struct SFindCtx
{
	HWND m_hWnd;
	int m_LargestArea;
};

static BOOL CALLBACK FindWindowProc(HWND hWnd, LPARAM lParam)
{
	auto *pCtx = (SFindCtx *)lParam;
	wchar_t aClass[128] = L"";
	GetClassNameW(hWnd, aClass, 128);
	if(wcscmp(aClass, s_pNeteaseClass) != 0)
		return TRUE;
	if(IsIconic(hWnd))
		return TRUE; // 最小化的窗口 PrintWindow 基本是黑图
	RECT R;
	if(!GetWindowRect(hWnd, &R))
		return TRUE;
	const int Area = (R.right - R.left) * (R.bottom - R.top);
	if(Area > pCtx->m_LargestArea)
	{
		pCtx->m_LargestArea = Area;
		pCtx->m_hWnd = hWnd;
	}
	return TRUE;
}

static HWND FindNeteaseWindow()
{
	SFindCtx Ctx = {nullptr, 0};
	EnumWindows(FindWindowProc, (LPARAM)&Ctx);
	return Ctx.m_hWnd;
}

// 抓窗口像素，返回 BGRA 缓冲区（自上而下）。失败返回 false。
static bool CaptureWindow(HWND hWnd, std::vector<uint8_t> &vPixels, int &W, int &H)
{
	RECT R;
	if(!GetWindowRect(hWnd, &R))
		return false;
	W = R.right - R.left;
	H = R.bottom - R.top;
	if(W < 200 || H < 200 || W > 10000 || H > 10000)
		return false;

	BITMAPINFO Info;
	memset(&Info, 0, sizeof(Info));
	Info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	Info.bmiHeader.biWidth = W;
	Info.bmiHeader.biHeight = -H; // 负值 = 自上而下
	Info.bmiHeader.biPlanes = 1;
	Info.bmiHeader.biBitCount = 32;
	Info.bmiHeader.biCompression = BI_RGB;

	void *pBits = nullptr;
	HBITMAP hBmp = CreateDIBSection(nullptr, &Info, DIB_RGB_COLORS, &pBits, nullptr, 0);
	if(!hBmp || !pBits)
		return false;
	HDC hMem = CreateCompatibleDC(nullptr);
	HGDIOBJ hOld = SelectObject(hMem, hBmp);

	// PW_RENDERFULLCONTENT = 2，Chrome/CEF 窗口必须带这个标志才画得出来
	const BOOL Ok = PrintWindow(hWnd, hMem, 2);

	SelectObject(hMem, hOld);
	DeleteDC(hMem);
	if(!Ok)
	{
		DeleteObject(hBmp);
		return false;
	}

	vPixels.resize((size_t)W * H * 4);
	memcpy(vPixels.data(), pBits, (size_t)W * H * 4);
	DeleteObject(hBmp);

	// 全黑说明没抓到内容（例如窗口被最小化/遮挡）
	const uint8_t *p = vPixels.data();
	bool AnyPixel = false;
	for(size_t i = 0; i < vPixels.size(); i += 4)
	{
		if(p[i] > 8 || p[i + 1] > 8 || p[i + 2] > 8)
		{
			AnyPixel = true;
			break;
		}
	}
	return AnyPixel;
}

// 取一行文字的 bbox 平均亮度（用原图像素，不看反色后的）
static int LineBrightness(const std::vector<uint8_t> &vPixels, int ImgW, int ImgH, int X, int Y, int W, int H)
{
	if(vPixels.empty())
		return 0;
	const int bX = std::max(0, X), bY = std::max(0, Y);
	const int eX = std::min(ImgW, X + W), eY = std::min(ImgH, Y + H);
	if(bX >= eX || bY >= eY)
		return 0;
	int64_t Sum = 0;
	int64_t Count = 0;
	for(int y = bY; y < eY; y++)
	{
		const uint8_t *pRow = vPixels.data() + ((size_t)y * ImgW + bX) * 4;
		for(int x = 0; x < eX - bX; x++)
		{
			const int Lum = (pRow[x * 4 + 2] * 299 + pRow[x * 4 + 1] * 587 + pRow[x * 4 + 0] * 114) / 1000;
			Sum += Lum;
			Count++;
		}
	}
	return Count > 0 ? (int)(Sum / Count) : 0;
}

static void WideToUtf8(const std::wstring &W, char *pOut, size_t OutSize)
{
	pOut[0] = 0;
	if(W.empty())
		return;
	const int Bytes = WideCharToMultiByte(CP_UTF8, 0, W.c_str(), (int)W.size(), nullptr, 0, nullptr, nullptr);
	std::vector<char> Temp((size_t)Bytes + 1);
	WideCharToMultiByte(CP_UTF8, 0, W.c_str(), (int)W.size(), Temp.data(), Bytes, nullptr, nullptr);
	Temp[Bytes] = 0;
	const size_t Copy = std::min((size_t)Bytes, OutSize - 1);
	memcpy(pOut, Temp.data(), Copy);
	pOut[Copy] = 0;
}

// 把抓下来的像素做一次反色交给 OCR：网易云是深色主题（亮字暗底），
// Windows OCR 对「浅底深字」识别明显更准。
static SoftwareBitmap MakeOcrBitmap(const std::vector<uint8_t> &vPixels, int W, int H)
{
	// 反色：网易云是深色主题（亮字暗底），Windows OCR 对「浅底深字」明显更准。
	// 复用同一块缓冲：每轮新建 8MB 会反复触发大块分配和缺页，
	// 只有工作线程用到，不需要加锁。
	static std::vector<uint8_t> s_vInverted;
	s_vInverted.resize(vPixels.size());
	std::vector<uint8_t> &vInverted = s_vInverted;
	for(size_t i = 0; i + 3 < vPixels.size(); i += 4)
	{
		vInverted[i + 0] = 255 - vPixels[i + 0];
		vInverted[i + 1] = 255 - vPixels[i + 1];
		vInverted[i + 2] = 255 - vPixels[i + 2];
		vInverted[i + 3] = 255;
	}

	// 抓到的 DIB 就是紧密排列的 BGRA、自上而下，正好可以直接当 Bgra8 塞进 SoftwareBitmap
	SoftwareBitmap Bmp(BitmapPixelFormat::Bgra8, W, H, BitmapAlphaMode::Ignore);
	auto Buffer = CryptographicBuffer::CreateFromByteArray(
		array_view<const uint8_t>(vInverted.data(), vInverted.data() + vInverted.size()));
	Bmp.CopyFromBuffer(Buffer);
	return Bmp;
}

// 在工作线程里做一次「抓图 + OCR」，结果发布到 g_Snapshot
static void CaptureAndRecognize()
{
	static OcrEngine s_Engine{nullptr};
	if(!s_Engine)
	{
		try
		{
			s_Engine = OcrEngine::TryCreateFromLanguage(Language(L"zh-Hans-CN"));
			if(!s_Engine)
				s_Engine = OcrEngine::TryCreateFromUserProfileLanguages();
		}
		catch(...)
		{
			s_Engine = nullptr;
		}
	}

	SMusicOcrSnapshot Snap;
	memset(&Snap, 0, sizeof(Snap));
	Snap.m_Tick = time_get();

	HWND hWnd = FindNeteaseWindow();
	// 同理，整窗 BGRA 约 8MB，复用容量避免每轮重新分配。
	static std::vector<uint8_t> s_vPixels;
	std::vector<uint8_t> &vPixels = s_vPixels;
	int W = 0, H = 0;
	if(!hWnd || !CaptureWindow(hWnd, vPixels, W, H) || !s_Engine)
	{
		Snap.m_bOk = false;
	}
	else
	{
		try
		{
			auto Bmp = MakeOcrBitmap(vPixels, W, H);
			auto Result = s_Engine.RecognizeAsync(Bmp).get();
			Snap.m_bOk = true;
			for(const auto &Line : Result.Lines())
			{
				if(Snap.m_NumLines >= 24)
					break;
				const auto Words = Line.Words();
				if(Words.Size() == 0)
					continue;
				float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
				for(const auto &Word : Words)
				{
					const auto R = Word.BoundingRect();
					x0 = std::min(x0, R.X);
					y0 = std::min(y0, R.Y);
					x1 = std::max(x1, R.X + R.Width);
					y1 = std::max(y1, R.Y + R.Height);
				}
				SMusicOcrLine &Out = Snap.m_aLines[Snap.m_NumLines];
				memset(&Out, 0, sizeof(Out));
				Out.m_X = (int)x0;
				Out.m_Y = (int)y0;
				Out.m_W = (int)(x1 - x0);
				Out.m_H = (int)(y1 - y0);
				Out.m_Bright = LineBrightness(vPixels, W, H, Out.m_X, Out.m_Y, Out.m_W, Out.m_H);
				WideToUtf8(std::wstring(Line.Text().c_str()), Out.m_aText, sizeof(Out.m_aText));
				if(Out.m_aText[0])
					Snap.m_NumLines++;
			}
		}
		catch(...)
		{
			Snap.m_bOk = false;
		}
	}

	{
		std::lock_guard<std::mutex> Lock(g_Mutex);
		g_Snapshot = Snap;
	}
	g_HasNew = true;
}

static void WorkerLoop()
{
	// WinRT 的 OCR 对象必须在本线程的 MTA 里创建和使用
	try
	{
		winrt::init_apartment(winrt::apartment_type::multi_threaded);
	}
	catch(...)
	{
	}

	while(g_Running)
	{
		if(!g_Want)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(300));
			continue;
		}
		CaptureAndRecognize();
		// 每次都要整窗 PrintWindow + 全图反色 + OCR，1.5 秒一次在跑图时纯属白白抢 CPU。
		// 歌词同步本身是按行对齐的，8 秒一次的校正完全够用。
		std::this_thread::sleep_for(std::chrono::milliseconds(8000));
	}
}

void MusicOcrStart()
{
	if(g_Running)
		return;
	g_Running = true;
	g_Thread = std::thread(WorkerLoop);
}

void MusicOcrStop()
{
	if(!g_Running)
		return;
	g_Running = false;
	if(g_Thread.joinable())
		g_Thread.join();
}

void MusicOcrSetWant(bool Want)
{
	g_Want = Want;
}

bool MusicOcrTake(SMusicOcrSnapshot *pOut)
{
	if(!g_HasNew)
		return false;
	std::lock_guard<std::mutex> Lock(g_Mutex);
	g_HasNew = false;
	*pOut = g_Snapshot;
	return true;
}

#else // 非 Windows：空实现

void MusicOcrStart() {}
void MusicOcrStop() {}
void MusicOcrSetWant(bool Want) { (void)Want; }
bool MusicOcrTake(SMusicOcrSnapshot *pOut)
{
	(void)pOut;
	return false;
}

#endif
