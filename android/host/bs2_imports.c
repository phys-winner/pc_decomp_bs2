/* BioShock 2 SP imports absent from the BS1 compatibility host.
 * common.dll exports and thiscall guest interfaces are in bs2_steam.c. */
#include "host.h"

static uint32_t directdraw_unavailable(void)
{
    uint32_t out = ARG(1);
    if (out && void_vm_writable(out, 4)) MEM32(out) = 0;
    return 0x80004005u; /* DDERR_GENERIC / E_FAIL; no DirectDraw device. */
}
WINAPI_EXPORT("ddraw.dll", DirectDrawCreate, 3) { return directdraw_unavailable(); }
WINAPI_EXPORT("ddraw.dll", DirectDrawCreateEx, 4) { return directdraw_unavailable(); }

/* Remaining import audit gaps. These are bounded first-boot placeholders, not
 * implementations of desktop dialogs, menus, GDI drawing, timers or DX9 tools.
 * TODO: promote an API to a real implementation only after a BS2 call-site needs it. */
#include "input.h"
static void clear_word(uint32_t p) { if (p && void_vm_writable(p, 4)) MEM32(p) = 0; }
static uint32_t unsupported(const char *api)
{
    static unsigned logged;
    if (logged++ < 64) void_log("[bs2-stub] %s unsupported", api);
    void_set_last_error(120); /* ERROR_CALL_NOT_IMPLEMENTED */
    return 0;
}
WINAPI_EXPORT("comdlg32.dll", GetSaveFileNameA, 1)
{
    return unsupported("GetSaveFileNameA");
}
WINAPI_EXPORT("comdlg32.dll", ChooseColorA, 1)
{
    return unsupported("ChooseColorA");
}
WINAPI_EXPORT("d3d9.dll", D3DPERF_BeginEvent, 2)
{
    return 0;
}
WINAPI_EXPORT("d3d9.dll", D3DPERF_EndEvent, 0)
{
    return 0;
}
WINAPI_EXPORT("kernel32.dll", GetWindowsDirectoryW, 2)
{
    return void_utf8_to_gw("C:\\Windows", ARG(0), ARG(1));
}
WINAPI_EXPORT("kernel32.dll", DebugBreak, 0)
{
    static uint64_t calls;   /* VertexSkinTask's DMA alignment check calls it per skinning chunk (files.c guest_line_quiet) */
    if (++calls <= 4 || !(calls & (calls - 1))) void_log("[bs2-stub] DebugBreak requested (%llu calls)", (unsigned long long)calls);
    return 0;
}
WINAPI_EXPORT("kernel32.dll", OpenFile, 3)
{
    void_set_last_error(50); return UINT32_MAX;
}
WINAPI_EXPORT("kernel32.dll", DeviceIoControl, 8)
{
    clear_word(ARG(6)); return unsupported("DeviceIoControl");
}
WINAPI_EXPORT("kernel32.dll", FormatMessageW, 7)
{
    if (ARG(0) & 0x100u) clear_word(ARG(4)); else if (ARG(5) && ARG(4) && void_vm_writable(ARG(4), 2)) MEM16(ARG(4)) = 0; void_set_last_error(317); return 0;
}
WINAPI_EXPORT("user32.dll", GetWindow, 2)
{
    return unsupported("GetWindow");
}
WINAPI_EXPORT("user32.dll", mouse_event, 5)
{
    uint32_t f = ARG(0);
    if (f & 1u) { if (f & 0x8000u) { int w, h; void_input_screen_size(&w, &h); void_input_mouse_warp((int)((uint64_t)(ARG(1) & 65535u) * (w - 1) / 65535u), (int)((uint64_t)(ARG(2) & 65535u) * (h - 1) / 65535u)); }
        else void_input_mouse_move((int32_t)ARG(1), (int32_t)ARG(2)); }
    for (int i = 0; i < 3; ++i) { if (f & (2u << (i * 2))) void_input_mouse_button(i, 1); if (f & (4u << (i * 2))) void_input_mouse_button(i, 0); }
    if (f & 0x800u) void_input_mouse_wheel((int32_t)ARG(3));
    return 0;
}
WINAPI_EXPORT("user32.dll", SendMessageTimeoutW, 7)
{
    clear_word(ARG(6)); return unsupported("SendMessageTimeoutW");
}
WINAPI_EXPORT("user32.dll", DrawTextExW, 6)
{
    return unsupported("DrawTextExW");
}
WINAPI_EXPORT("user32.dll", DrawTextExA, 6)
{
    return unsupported("DrawTextExA");
}
WINAPI_EXPORT("user32.dll", GetUpdateRect, 3)
{
    return unsupported("GetUpdateRect");
}
WINAPI_EXPORT("user32.dll", GetWindowInfo, 2)
{
    return unsupported("GetWindowInfo");
}
WINAPI_EXPORT("user32.dll", EndDeferWindowPos, 1)
{
    return unsupported("EndDeferWindowPos");
}
WINAPI_EXPORT("user32.dll", BeginDeferWindowPos, 1)
{
    return unsupported("BeginDeferWindowPos");
}
WINAPI_EXPORT("user32.dll", CreateDialogIndirectParamA, 5)
{
    return unsupported("CreateDialogIndirectParamA");
}
WINAPI_EXPORT("user32.dll", GetDlgCtrlID, 1)
{
    return unsupported("GetDlgCtrlID");
}
WINAPI_EXPORT("user32.dll", AppendMenuW, 4)
{
    return unsupported("AppendMenuW");
}
WINAPI_EXPORT("user32.dll", DrawFocusRect, 2)
{
    return unsupported("DrawFocusRect");
}
WINAPI_EXPORT("user32.dll", GetIconInfo, 2)
{
    return unsupported("GetIconInfo");
}
WINAPI_EXPORT("user32.dll", DrawIcon, 4)
{
    return unsupported("DrawIcon");
}
WINAPI_EXPORT("user32.dll", FrameRect, 3)
{
    return unsupported("FrameRect");
}
WINAPI_EXPORT("user32.dll", DrawTextW, 5)
{
    return unsupported("DrawTextW");
}
WINAPI_EXPORT("user32.dll", SetTimer, 4)
{
    return unsupported("SetTimer");
}
WINAPI_EXPORT("user32.dll", CheckMenuItem, 3)
{
    return UINT32_MAX;
}
WINAPI_EXPORT("user32.dll", CreatePopupMenu, 0)
{
    return unsupported("CreatePopupMenu");
}
WINAPI_EXPORT("user32.dll", InsertMenuItemA, 4)
{
    return unsupported("InsertMenuItemA");
}
WINAPI_EXPORT("user32.dll", EnumChildWindows, 3)
{
    return unsupported("EnumChildWindows");
}
WINAPI_EXPORT("user32.dll", GetSubMenu, 2)
{
    return unsupported("GetSubMenu");
}
WINAPI_EXPORT("user32.dll", TrackPopupMenu, 7)
{
    return unsupported("TrackPopupMenu");
}
WINAPI_EXPORT("user32.dll", DestroyMenu, 1)
{
    return unsupported("DestroyMenu");
}
WINAPI_EXPORT("user32.dll", LoadMenuW, 2)
{
    return unsupported("LoadMenuW");
}
WINAPI_EXPORT("user32.dll", LoadMenuA, 2)
{
    return unsupported("LoadMenuA");
}
WINAPI_EXPORT("user32.dll", GetMenuItemCount, 1)
{
    return UINT32_MAX;
}
WINAPI_EXPORT("user32.dll", GetMenuItemInfoA, 4)
{
    return unsupported("GetMenuItemInfoA");
}
WINAPI_EXPORT("user32.dll", SetMenuItemInfoA, 4)
{
    return unsupported("SetMenuItemInfoA");
}
WINAPI_EXPORT("user32.dll", GetMenuItemInfoW, 4)
{
    return unsupported("GetMenuItemInfoW");
}
WINAPI_EXPORT("user32.dll", SetMenuItemInfoW, 4)
{
    return unsupported("SetMenuItemInfoW");
}
WINAPI_EXPORT("user32.dll", DrawEdge, 4)
{
    return unsupported("DrawEdge");
}
WINAPI_EXPORT("user32.dll", BeginPaint, 2)
{
    return unsupported("BeginPaint");
}
WINAPI_EXPORT("user32.dll", IsWindowEnabled, 1)
{
    return unsupported("IsWindowEnabled");
}
WINAPI_EXPORT("user32.dll", EndPaint, 2)
{
    return unsupported("EndPaint");
}
WINAPI_EXPORT("user32.dll", FillRect, 3)
{
    return unsupported("FillRect");
}
WINAPI_EXPORT("user32.dll", WindowFromPoint, 2)
{
    return unsupported("WindowFromPoint");
}
CDECL_EXPORT("user32.dll", wsprintfW) { if (ARG(0) && void_vm_writable(ARG(0), 2)) MEM16(ARG(0)) = 0; return 0; }
WINAPI_EXPORT("user32.dll", KillTimer, 2)
{
    return unsupported("KillTimer");
}
WINAPI_EXPORT("user32.dll", keybd_event, 4)
{
    void_input_key(ARG(0) & 255u, !(ARG(2) & 2u)); return 0;
}
WINAPI_EXPORT("user32.dll", GetMenuState, 3)
{
    return UINT32_MAX;
}
WINAPI_EXPORT("user32.dll", BringWindowToTop, 1)
{
    return unsupported("BringWindowToTop");
}
WINAPI_EXPORT("user32.dll", SetParent, 2)
{
    return unsupported("SetParent");
}
WINAPI_EXPORT("user32.dll", CloseClipboard, 0)
{
    return unsupported("CloseClipboard");
}
WINAPI_EXPORT("user32.dll", SetClipboardData, 2)
{
    return unsupported("SetClipboardData");
}
WINAPI_EXPORT("user32.dll", EmptyClipboard, 0)
{
    return unsupported("EmptyClipboard");
}
WINAPI_EXPORT("user32.dll", OpenClipboard, 1)
{
    return unsupported("OpenClipboard");
}
WINAPI_EXPORT("user32.dll", GetClipboardData, 1)
{
    return unsupported("GetClipboardData");
}
WINAPI_EXPORT("user32.dll", CharLowerBuffA, 2)
{
    uint32_t p = ARG(0), n = ARG(1);
    if (!p || !void_vm_writable(p, n)) return 0;
    for (uint32_t i = 0; i < n; ++i) if (MEM8(p + i) >= 'A' && MEM8(p + i) <= 'Z') MEM8(p + i) += 'a' - 'A';
    return n;
}
WINAPI_EXPORT("gdi32.dll", LineTo, 3)
{
    return unsupported("LineTo");
}
WINAPI_EXPORT("gdi32.dll", MoveToEx, 4)
{
    return unsupported("MoveToEx");
}
WINAPI_EXPORT("gdi32.dll", CreatePen, 3)
{
    return unsupported("CreatePen");
}
WINAPI_EXPORT("gdi32.dll", BitBlt, 9)
{
    return unsupported("BitBlt");
}
WINAPI_EXPORT("gdi32.dll", Rectangle, 5)
{
    return unsupported("Rectangle");
}
WINAPI_EXPORT("advapi32.dll", RegSetValueExA, 6)
{
    return 5; /* ERROR_ACCESS_DENIED */
}
WINAPI_EXPORT("advapi32.dll", RegEnumKeyA, 4)
{
    if (ARG(3) && ARG(2) && void_vm_writable(ARG(2), 1)) MEM8(ARG(2)) = 0; return 259; /* ERROR_NO_MORE_ITEMS */
}
WINAPI_EXPORT("shell32.dll", ShellExecuteA, 6)
{
    return 5; /* SE_ERR_ACCESSDENIED; no external process. */
}
WINAPI_EXPORT("shell32.dll", ShellExecuteW, 6)
{
    return 5; /* SE_ERR_ACCESSDENIED; no external process. */
}
WINAPI_EXPORT("shell32.dll", Shell_NotifyIconA, 2)
{
    return unsupported("Shell_NotifyIconA");
}
WINAPI_EXPORT("wsock32.dll", WSAAsyncSelect, 4)
{
    void_set_last_error(10045); return UINT32_MAX; /* WSAEOPNOTSUPP */
}
WINAPI_EXPORT("dbghelp.dll", SymLoadModule64, 7)
{
    g_edx = 0; return 0; /* DWORD64 failure in EDX:EAX */
}
WINAPI_EXPORT("dbghelp.dll", SymGetSymFromAddr64, 5)
{
    if (ARG(3) && void_vm_writable(ARG(3), 8)) memset(GPTR(ARG(3)), 0, 8); return 0;
}
WINAPI_EXPORT("msimg32.dll", TransparentBlt, 11)
{
    return unsupported("TransparentBlt");
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXGetShaderConstantTable, 2)
{
    clear_word(ARG(1)); return 0x80004001u;
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXPreprocessShader, 6)
{
    clear_word(ARG(4)); clear_word(ARG(5)); return 0x80004001u;
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXCheckVersion, 2)
{
    return unsupported("D3DXCheckVersion");
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXDisassembleShader, 4)
{
    clear_word(ARG(3)); return 0x80004001u;
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXGetPixelShaderProfile, 1)
{
    return 0;
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXGetVertexShaderProfile, 1)
{
    return 0;
}
WINAPI_EXPORT("d3dx9_33.dll", D3DXCreateEffectCompiler, 7)
{
    clear_word(ARG(5)); clear_word(ARG(6)); return 0x80004001u;
}
WINAPI_EXPORT("ole32.dll", CLSIDFromString, 2)
{
    if (ARG(1) && void_vm_writable(ARG(1), 16)) memset(GPTR(ARG(1)), 0, 16); return 0x80004001u;
}
