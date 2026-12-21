#include "UserTile.h"
#include <windowsx.h>
#include <uxtheme.h>
#include <vsstyle.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wtsapi32.h>
#include "FlyoutFix.h"

// The flyout from the Windhawk "Taskbar User Tile Flyout" mod, written again as plain
// Win32 for the wrapper. The wrapper runs on minCRT without the C++ library and does not
// load GDI+, so the string, vector and GDI+ parts of the mod became fixed buffers, GDI
// and the picture the compact flyout already decodes. Chosen with 7850UserTileFlyout = 1,
// see UserTile_UseModFlyout. Aero, Basic and Classic each get their own look the way the
// mod does it. English only, there is no language or hotkey setting here

// util.h, the same forward declaration FlyoutFix.cpp uses
bool IsClassicTheme(void);
bool IsCompositionManuallyDisabled(void);

// Owned by UserTileFlyout.cpp, the account picture decoded at the size asked for, which
// the caller frees, and the display name
HBITMAP UserTile_TakePictureBitmap(int side);
void UserTile_GetDisplayName(WCHAR* out, int cch);

#define MF_CLASS L"E7UserTileModFlyout"

enum MfAction { MF_NONE = -1, MF_SETTINGS, MF_LOOK, MF_SWITCH, MF_LOGOFF, MF_LOCK, MF_COUNT };
enum MfMode { MF_AERO, MF_BASIC, MF_CLASSIC };

#define MF_W 250
#define MF_H 216

struct MfItem { const WCHAR* text; RECT rc; };

static const RECT g_mfPicture = { 133, 23, 231, 121 };
static const MfItem g_mfItems[MF_COUNT] = {
	{ L"My Settings", { 0,  43, 128,  69 } },
	{ L"My Look",     { 0,  72, 128,  98 } },
	{ L"Switch user", { 0, 130, MF_W, 158 } },
	{ L"Log off",     { 0, 158, MF_W, 187 } },
	{ L"Lock PC",     { 0, 187, MF_W, MF_H } },
};

struct MfTheme
{
	COLORREF bg, titleBar, titleText, pictureBg, separator, hoverBg, link, linkHover;
};

// The Aero look is always the light one, the other flyouts in the wrapper are light too
static const MfTheme g_mfLight = {
	RGB(255, 255, 255), RGB(130, 130, 130), RGB(0, 0, 0), RGB(247, 247, 247),
	RGB(200, 200, 200), RGB(229, 241, 251), RGB(30, 100, 200), RGB(0, 60, 140)
};
static MfTheme g_mfSystem = g_mfLight;

static HWND     g_mfHwnd = nullptr;
static ATOM     g_mfClass = 0;
static HFONT    g_mfFont = nullptr, g_mfFontBold = nullptr;
static HBITMAP  g_mfPic = nullptr;          // picture scaled to the box, ours to free
static bool     g_mfPicAlpha = false;
static UINT     g_mfDpi = 96;
static MfMode   g_mfMode = MF_AERO;
static bool     g_mfFrame = false;          // WS_THICKFRAME, so DWM draws the border
static int      g_mfHover = MF_NONE;
static int      g_mfPressed = MF_NONE;
static WCHAR    g_mfName[256] = L"User";

static inline int MfMin(int a, int b) { return a < b ? a : b; }
static inline int MfMax(int a, int b) { return a > b ? a : b; }

static int MfS(int value) { return MulDiv(value, (int)g_mfDpi, 96); }

static RECT MfScaled(RECT r)
{
	RECT s = { MfS(r.left), MfS(r.top), MfS(r.right), MfS(r.bottom) };
	return s;
}

static void MfFill(HDC dc, const RECT& r, COLORREF c)
{
	HBRUSH b = CreateSolidBrush(c);
	FillRect(dc, &r, b);
	DeleteObject(b);
}

//---Theme mode-----------------------------------------------

// Same three answers the mod gets from IsThemeActive and DwmIsCompositionEnabled, but taken
// from the wrapper's own theme state, which is what the other flyouts here decide by
static MfMode MfDetectMode()
{
	if (!IsAppThemed() || IsClassicTheme())
		return MF_CLASSIC;

	BOOL composed = FALSE;
	bool dwmOn = SUCCEEDED(DwmIsCompositionEnabled(&composed)) && composed;
	if (!dwmOn || !IsCompositionActive() || IsCompositionManuallyDisabled())
		return MF_BASIC;
	return MF_AERO;
}

// Basic and Classic use the live system colors. The Windows 7 scheme gives the #646464
// frame and the gray title bar, the classic scheme black and gray
static void MfUpdateSystemTheme()
{
	bool classic = g_mfMode == MF_CLASSIC;
	g_mfSystem.bg         = GetSysColor(COLOR_WINDOW);
	g_mfSystem.titleBar   = GetSysColor(COLOR_GRAYTEXT);
	g_mfSystem.titleText  = GetSysColor(COLOR_WINDOWTEXT);
	g_mfSystem.pictureBg  = GetSysColor(COLOR_WINDOW);
	g_mfSystem.separator  = RGB(221, 224, 226);
	g_mfSystem.hoverBg    = classic ? GetSysColor(COLOR_3DLIGHT) : g_mfLight.hoverBg;
	g_mfSystem.link       = GetSysColor(COLOR_HOTLIGHT);
	g_mfSystem.linkHover  = GetSysColor(COLOR_HOTLIGHT);
}

static const MfTheme& MfT()
{
	return g_mfMode != MF_AERO ? g_mfSystem : g_mfLight;
}

//---Account--------------------------------------------------

static void MfSetDpi(UINT dpi)
{
	g_mfDpi = dpi ? dpi : 96;
	if (g_mfFont)     DeleteObject(g_mfFont);
	if (g_mfFontBold) DeleteObject(g_mfFontBold);
	g_mfFont = CreateFontW(-MfS(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
	g_mfFontBold = CreateFontW(-MfS(12), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
		DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
		CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
}

// The account picture decoded at the size of the box, so painting is one blit and nothing
// is stretched. If the decoder hands back some other size it is scaled here instead
static void MfRebuildPicture()
{
	if (g_mfPic)
	{
		DeleteObject(g_mfPic);
		g_mfPic = nullptr;
	}
	g_mfPicAlpha = false;

	int pw = MfS(g_mfPicture.right - g_mfPicture.left);
	int ph = MfS(g_mfPicture.bottom - g_mfPicture.top);

	HBITMAP src = UserTile_TakePictureBitmap(pw);
	if (!src)
		return;

	BITMAP bm = {};
	if (!GetObjectW(src, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0)
	{
		DeleteObject(src);
		return;
	}
	dbgprintf(L"mod flyout: picture decoded %ldx%ld for a %dx%d box, %d bpp",
		bm.bmWidth, bm.bmHeight, pw, ph, (int)bm.bmBitsPixel);

	if (bm.bmWidth == pw && bm.bmHeight == ph && bm.bmBitsPixel == 32)
	{
		g_mfPic = src;              // premultiplied, the same bitmap the compact flyout paints
		g_mfPicAlpha = true;
		return;
	}

	// Not the size asked for, crop to a square from the middle and scale
	HDC screen = GetDC(nullptr);
	HDC srcDc = CreateCompatibleDC(screen);
	HDC dstDc = CreateCompatibleDC(screen);

	BITMAPINFO bi = {};
	bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
	bi.bmiHeader.biWidth = pw;
	bi.bmiHeader.biHeight = -ph;
	bi.bmiHeader.biPlanes = 1;
	bi.bmiHeader.biBitCount = 32;
	bi.bmiHeader.biCompression = BI_RGB;
	void* bits = nullptr;
	HBITMAP dib = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);

	if (srcDc && dstDc && dib)
	{
		HGDIOBJ oldSrc = SelectObject(srcDc, src);
		if (oldSrc)
		{
			HGDIOBJ oldDst = SelectObject(dstDc, dib);
			SetStretchBltMode(dstDc, HALFTONE);
			SetBrushOrgEx(dstDc, 0, 0, nullptr);
			int side = MfMin((int)bm.bmWidth, (int)bm.bmHeight);
			StretchBlt(dstDc, 0, 0, pw, ph, srcDc,
				(bm.bmWidth - side) / 2, (bm.bmHeight - side) / 2, side, side, SRCCOPY);
			SelectObject(dstDc, oldDst);
			SelectObject(srcDc, oldSrc);
			GdiFlush();

			// GDI leaves the alpha byte at zero when it draws into a 32 bit surface, so make
			// the square solid and paint it with a plain copy
			DWORD* px = (DWORD*)bits;
			for (int i = 0; i < pw * ph; i++)
				px[i] |= 0xFF000000;

			g_mfPic = dib;
			dib = nullptr;
		}
	}
	if (dib)
		DeleteObject(dib);
	if (srcDc) DeleteDC(srcDc);
	if (dstDc) DeleteDC(dstDc);
	ReleaseDC(nullptr, screen);
	DeleteObject(src);
}

//---Actions--------------------------------------------------

static void MfDoAction(int action)
{
	switch (action)
	{
	case MF_SETTINGS:
		ShellExecuteW(nullptr, L"open", L"ms-settings:yourinfo", nullptr, nullptr, SW_SHOWNORMAL);
		break;
	case MF_LOOK:
		// User Accounts, the change picture page
		ShellExecuteW(nullptr, L"open", L"control.exe",
			L"/name Microsoft.UserAccounts /page pagePickMyPicture", nullptr, SW_SHOWNORMAL);
		break;
	case MF_SWITCH:
		WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, FALSE);
		break;
	case MF_LOGOFF:
		ExitWindowsEx(EWX_LOGOFF, 0);
		break;
	case MF_LOCK:
		LockWorkStation();
		break;
	}
}

static int MfHitTest(int x, int y)
{
	POINT p = { x, y };
	for (int i = 0; i < MF_COUNT; i++)
	{
		RECT r = MfScaled(g_mfItems[i].rc);
		if (PtInRect(&r, p))
			return i;
	}
	return MF_NONE;
}

//---Painting-------------------------------------------------

static bool MfDrawThemeHover(HWND hwnd, HDC dc, const RECT& r)
{
	HTHEME theme = OpenThemeData(hwnd, L"Explorer::ListView");
	if (!theme)
		return false;
	HRESULT hr = DrawThemeBackground(theme, dc, LVP_LISTITEM, LISS_HOT, &r, nullptr);
	CloseThemeData(theme);
	return SUCCEEDED(hr);
}

static void MfPaint(HWND hwnd)
{
	PAINTSTRUCT ps;
	HDC target = BeginPaint(hwnd, &ps);
	RECT client;
	GetClientRect(hwnd, &client);

	HDC dc = CreateCompatibleDC(target);
	HBITMAP buffer = CreateCompatibleBitmap(target, client.right, client.bottom);
	HGDIOBJ oldBitmap = SelectObject(dc, buffer);
	const MfTheme& theme = MfT();

	MfFill(dc, client, theme.bg);

	RECT bar = MfScaled({ 0, 0, MF_W, 16 });
	MfFill(dc, bar, theme.titleBar);

	HGDIOBJ oldFont = SelectObject(dc, g_mfFontBold ? g_mfFontBold : g_mfFont);
	SetBkMode(dc, TRANSPARENT);
	SetTextColor(dc, theme.titleText);
	RECT title = MfScaled({ 2, 0, MF_W - 3, 16 });
	DrawTextW(dc, g_mfName, -1, &title,
		DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_END_ELLIPSIS | DT_NOPREFIX);
	SelectObject(dc, g_mfFont);                 // everything below is regular weight

	RECT picture = MfScaled(g_mfPicture);
	MfFill(dc, picture, theme.pictureBg);
	int pw = picture.right - picture.left;
	int ph = picture.bottom - picture.top;
	if (g_mfPic)
	{
		HDC pd = CreateCompatibleDC(dc);
		HGDIOBJ oldPic = SelectObject(pd, g_mfPic);
		if (g_mfPicAlpha)
		{
			BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
			AlphaBlend(dc, picture.left, picture.top, pw, ph, pd, 0, 0, pw, ph, bf);
		}
		else
		{
			BitBlt(dc, picture.left, picture.top, pw, ph, pd, 0, 0, SRCCOPY);
		}
		SelectObject(pd, oldPic);
		DeleteDC(pd);
	}
	else
	{
		// No picture found, a plain head and shoulders
		int save = SaveDC(dc);
		IntersectClipRect(dc, picture.left, picture.top, picture.right, picture.bottom);
		HBRUSH ink = CreateSolidBrush(RGB(145, 145, 145));
		HGDIOBJ oldBrush = SelectObject(dc, ink);
		HGDIOBJ oldPen = SelectObject(dc, GetStockObject(NULL_PEN));
		Ellipse(dc, MfS(167), MfS(43), MfS(197), MfS(73));
		Ellipse(dc, MfS(159), MfS(77), MfS(205), MfS(125));
		SelectObject(dc, oldPen);
		SelectObject(dc, oldBrush);
		DeleteObject(ink);
		RestoreDC(dc, save);
	}

	// The classic look has no line above Switch user
	if (g_mfMode != MF_CLASSIC)
	{
		RECT sep = { 0, MfS(129), client.right, MfS(129) + 1 };
		MfFill(dc, sep, theme.separator);
	}

	for (int i = 0; i < MF_COUNT; i++)
	{
		RECT r = MfScaled(g_mfItems[i].rc);
		// Classic is a plain 3D light box, never the visual style
		if (i == g_mfHover && (g_mfMode == MF_CLASSIC || !MfDrawThemeHover(hwnd, dc, r)))
			MfFill(dc, r, theme.hoverBg);
		SetTextColor(dc, i == g_mfHover ? theme.linkHover : theme.link);
		r.left += MfS(22);
		DrawTextW(dc, g_mfItems[i].text, -1, &r,
			DT_SINGLELINE | DT_VCENTER | DT_LEFT | DT_NOPREFIX | DT_END_ELLIPSIS);
	}

	// With the thick glass frame DWM draws the border, without it we do
	if (!g_mfFrame)
	{
		COLORREF borderColor = g_mfMode != MF_AERO ? GetSysColor(COLOR_WINDOWFRAME) : theme.separator;
		HBRUSH border = CreateSolidBrush(borderColor);
		FrameRect(dc, &client, border);
		DeleteObject(border);
	}

	SelectObject(dc, oldFont);
	BitBlt(target, 0, 0, client.right, client.bottom, dc, 0, 0, SRCCOPY);
	SelectObject(dc, oldBitmap);
	DeleteObject(buffer);
	DeleteDC(dc);
	EndPaint(hwnd, &ps);
}

//---Window---------------------------------------------------

static LRESULT CALLBACK MfProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
	switch (msg)
	{
	case WM_NCHITTEST:
		// A glass frame must answer clicks, collapsing it to a dead border also stops
		// it being dragged or resized
		return LockFrameHit(DefWindowProcW(hwnd, msg, wp, lp));

	case WM_NCLBUTTONDOWN:
	case WM_NCLBUTTONDBLCLK:
	case WM_SYSCOMMAND:
		if (IsFrameDragMessage(msg, wp))
			return 0;
		break;

	case WM_ERASEBKGND:
		return 1;

	case WM_PAINT:
		MfPaint(hwnd);
		return 0;

	case WM_SYSCOLORCHANGE:
	case WM_THEMECHANGED:
	case WM_DWMCOMPOSITIONCHANGED:
		// The mode itself is read again the next time the flyout opens
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_MOUSEMOVE:
	{
		int hover = MfHitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
		if (hover != g_mfHover)
		{
			g_mfHover = hover;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		TRACKMOUSEEVENT t = { sizeof(t), TME_LEAVE, hwnd, 0 };
		TrackMouseEvent(&t);
		return 0;
	}

	case WM_MOUSELEAVE:
		g_mfHover = MF_NONE;
		InvalidateRect(hwnd, nullptr, FALSE);
		return 0;

	case WM_LBUTTONDOWN:
		g_mfPressed = MfHitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
		if (g_mfPressed != MF_NONE)
			SetCapture(hwnd);
		return 0;

	case WM_LBUTTONUP:
	{
		int hit = MfHitTest(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
		int pressed = g_mfPressed;
		g_mfPressed = MF_NONE;
		if (GetCapture() == hwnd)
			ReleaseCapture();
		if (hit != MF_NONE && hit == pressed)
		{
			ShowWindow(hwnd, SW_HIDE);
			MfDoAction(hit);
		}
		return 0;
	}

	case WM_CAPTURECHANGED:
		g_mfPressed = MF_NONE;
		return 0;

	case WM_ACTIVATE:
		// The tile click that closes it again is told apart by the wrapper's
		// was-visible flag, so this can always hide
		if (LOWORD(wp) == WA_INACTIVE)
			ShowWindow(hwnd, SW_HIDE);
		return 0;

	case WM_MOUSEACTIVATE:
		return MA_ACTIVATE;

	case WM_KEYDOWN:
		if (wp == VK_ESCAPE)
		{
			ShowWindow(hwnd, SW_HIDE);
		}
		else if (wp == VK_DOWN || wp == VK_UP || wp == VK_TAB)
		{
			bool back = wp == VK_UP || (wp == VK_TAB && (GetKeyState(VK_SHIFT) & 0x8000));
			g_mfHover = g_mfHover == MF_NONE ? (back ? MF_COUNT - 1 : 0)
				: (g_mfHover + (back ? MF_COUNT - 1 : 1)) % MF_COUNT;
			InvalidateRect(hwnd, nullptr, FALSE);
		}
		else if ((wp == VK_RETURN || wp == VK_SPACE) && g_mfHover != MF_NONE)
		{
			int action = g_mfHover;
			ShowWindow(hwnd, SW_HIDE);
			MfDoAction(action);
		}
		return 0;

	case WM_DESTROY:
		if (hwnd == g_mfHwnd)
			g_mfHwnd = nullptr;
		break;
	}
	return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool MfEnsureWindow()
{
	if (g_mfHwnd && IsWindow(g_mfHwnd))
		return true;

	HMODULE hInst = GetModuleHandleW(nullptr);
	if (!g_mfClass)
	{
		WNDCLASSEXW wc = {};
		wc.cbSize = sizeof(wc);
		wc.lpfnWndProc = MfProc;
		wc.hInstance = hInst;
		wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
		wc.lpszClassName = MF_CLASS;
		g_mfClass = RegisterClassExW(&wc);
		if (!g_mfClass)
		{
			dbgprintf(L"mod flyout: class register failed %lu", GetLastError());
			return false;
		}
	}

	g_mfHwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, MF_CLASS, L"User",
		WS_POPUP, 0, 0, MF_W, MF_H, nullptr, nullptr, hInst, nullptr);
	if (!g_mfHwnd)
	{
		dbgprintf(L"mod flyout: create failed %lu", GetLastError());
		return false;
	}
	return true;
}

//---Entry points---------------------------------------------

void ModFlyout_Show(HWND tile)
{
	if (!MfEnsureWindow())
		return;

	// Mode and frame first, they decide the size and where it sits
	g_mfMode = MfDetectMode();
	MfUpdateSystemTheme();
	ApplyFlyoutFrame(g_mfHwnd);
	g_mfFrame = (GetWindowLongPtrW(g_mfHwnd, GWL_STYLE) & WS_THICKFRAME) != 0;
	if (g_mfFrame)
	{
		DWORD policy = 2;       // DWMNCRP_ENABLED
		DwmSetWindowAttribute(g_mfHwnd, 2 /*DWMWA_NCRENDERING_POLICY*/, &policy, sizeof(policy));
	}

	HDC screen = GetDC(nullptr);
	UINT dpi = screen ? (UINT)GetDeviceCaps(screen, LOGPIXELSX) : 96;
	if (screen) ReleaseDC(nullptr, screen);
	MfSetDpi(dpi);

	UserTile_GetDisplayName(g_mfName, ARRAYSIZE(g_mfName));
	MfRebuildPicture();
	g_mfHover = g_mfPressed = MF_NONE;

	RECT outer = { 0, 0, MfS(MF_W), MfS(MF_H) };
	AdjustWindowRectEx(&outer, (DWORD)GetWindowLongPtrW(g_mfHwnd, GWL_STYLE), FALSE,
		(DWORD)GetWindowLongPtrW(g_mfHwnd, GWL_EXSTYLE));
	int outerW = outer.right - outer.left;
	int outerH = outer.bottom - outer.top;

	RECT tr = {};
	GetWindowRect(tile, &tr);
	MONITORINFO mi = {};
	mi.cbSize = sizeof(mi);
	GetMonitorInfoW(MonitorFromWindow(tile, MONITOR_DEFAULTTOPRIMARY), &mi);
	const RECT& wa = mi.rcWork;

	// Glass flyouts float off the taskbar, Basic and Classic ones sit right on it
	int gap = g_mfFrame ? NativeFlyoutGap() : 0;
	int x = tr.right - outerW;
	int y = wa.bottom - outerH - gap;
	if (tr.top >= wa.bottom)                     // taskbar along the bottom
	{
		y = wa.bottom - outerH - gap;
	}
	else if (tr.bottom <= wa.top)                // along the top
	{
		y = wa.top + gap;
	}
	else if (tr.right <= wa.left)                // along the left
	{
		x = wa.left + gap;
	}
	else if (tr.left >= wa.right)                // along the right
	{
		x = wa.right - outerW - gap;
	}
	x = MfMax(wa.left, MfMin(x, wa.right - outerW));
	y = MfMax(wa.top, MfMin(y, wa.bottom - outerH));

	dbgprintf(L"mod flyout: mode %d frame %d dpi %u at (%d,%d) %dx%d",
		(int)g_mfMode, (int)g_mfFrame, g_mfDpi, x, y, outerW, outerH);

	SetWindowPos(g_mfHwnd, HWND_TOPMOST, x, y, outerW, outerH,
		SWP_SHOWWINDOW | SWP_FRAMECHANGED);
	SetForegroundWindow(g_mfHwnd);
	InvalidateRect(g_mfHwnd, nullptr, FALSE);
}

bool ModFlyout_IsShown(void)
{
	return g_mfHwnd && IsWindow(g_mfHwnd) && IsWindowVisible(g_mfHwnd);
}

void ModFlyout_Hide(void)
{
	if (g_mfHwnd && IsWindow(g_mfHwnd))
		ShowWindow(g_mfHwnd, SW_HIDE);
}

void ModFlyout_Destroy(void)
{
	if (g_mfHwnd && IsWindow(g_mfHwnd))
		DestroyWindow(g_mfHwnd);
	g_mfHwnd = nullptr;
	if (g_mfClass)
	{
		UnregisterClassW(MF_CLASS, GetModuleHandleW(nullptr));
		g_mfClass = 0;
	}
	if (g_mfFont)     { DeleteObject(g_mfFont);     g_mfFont = nullptr; }
	if (g_mfFontBold) { DeleteObject(g_mfFontBold); g_mfFontBold = nullptr; }
	if (g_mfPic)      { DeleteObject(g_mfPic);      g_mfPic = nullptr; }
}
