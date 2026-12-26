#include "lvgl.h"
#include "app_ui.h"
#include "desktop.h"
#include "user_config.h"
#include <windows.h>
#include <windowsx.h>

#ifdef LCD216_DESKTOP
#define APP_UI_H_RES BSP_LCD_H_RES
#define APP_UI_V_RES BSP_LCD_V_RES
#define WINDOW_TITLE L"AMOLED 2.16  |  480 x 480  |  LVGL 9.5  |  Offline"
#define ZOOM_PERCENT 150
#else
#define WINDOW_TITLE L"LCD 3.49  |  640 x 172  |  LVGL 9.5  |  200%"
#define ZOOM_PERCENT 200

static uint16_t regs[16] = {[4] = 1, [5] = 1, [6] = 1};
static uint8_t slave_addr = 1;

void bsp_rs485_reg_set(uint16_t idx, uint16_t val)
{
    regs[idx] = val;
}

uint16_t bsp_rs485_reg_get(uint16_t idx)
{
    return regs[idx];
}

void bsp_rs485_get_display_values(uint16_t *value0, uint16_t *value1)
{
    *value0 = regs[0];
    *value1 = regs[1];
}

uint8_t bsp_rs485_get_slave_addr(void)
{
    return slave_addr;
}

esp_err_t bsp_rs485_set_slave_addr(uint8_t addr)
{
    if (addr != 4 && addr != 5 && addr != 6 && addr != 8) return ESP_ERR_INVALID_ARG;
    if (addr != slave_addr) {
        regs[0] = regs[1] = regs[4] = regs[5] = 0;
        slave_addr = addr;
    }
    return ESP_OK;
}
#endif

/* Keep the last complete RGB565 frame available for every WM_PAINT. */
static uint32_t frame[APP_UI_H_RES * APP_UI_V_RES / 2];
static lv_indev_t *pointer;
static lv_point_t point;
static bool pressed;

static void flush(lv_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    (void)area;
    (void)pixels;
    InvalidateRect(lv_display_get_user_data(display), NULL, FALSE);
    lv_display_flush_ready(display);
}

static void read_pointer(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = point;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    RECT client;
    switch (msg) {
    case WM_PAINT: {
        static const struct {
            BITMAPINFOHEADER header;
            DWORD masks[3];
        } bitmap = {
            {sizeof(BITMAPINFOHEADER), APP_UI_H_RES, -APP_UI_V_RES, 1, 16, BI_BITFIELDS},
            {0xf800, 0x07e0, 0x001f}
        };
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        GetClientRect(hwnd, &client);
        int rows = StretchDIBits(dc, 0, 0, client.right, client.bottom,
                                 0, 0, APP_UI_H_RES, APP_UI_V_RES, frame,
                                 (const BITMAPINFO *)&bitmap, DIB_RGB_COLORS, SRCCOPY);
        EndPaint(hwnd, &ps);
        if (!rows || rows == (int)GDI_ERROR) {
            MessageBoxW(hwnd, L"Cannot display RGB565 frame.", WINDOW_TITLE, MB_ICONERROR);
            PostQuitMessage(1);
        }
        return 0;
    }
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_MOUSEMOVE:
        if (!pointer || (msg == WM_MOUSEMOVE && !pressed)) return 0;
        GetClientRect(hwnd, &client);
        if (!client.right || !client.bottom) return 0;
        point.x = GET_X_LPARAM(lp) * APP_UI_H_RES / client.right;
        point.y = GET_Y_LPARAM(lp) * APP_UI_V_RES / client.bottom;
        pressed = msg != WM_LBUTTONUP;
        if (msg == WM_LBUTTONDOWN) SetCapture(hwnd);
        lv_indev_read(pointer);
        if (msg == WM_LBUTTONUP) ReleaseCapture();
        return 0;
    case WM_CAPTURECHANGED:
        if (pressed) {
            pressed = false;
            lv_indev_read(pointer);
        }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static uint32_t ticks(void)
{
    return (uint32_t)GetTickCount64();
}

int main(void)
{
    SetProcessDPIAware();
    WNDCLASSW cls = {.lpfnWndProc = window_proc, .hInstance = GetModuleHandleW(NULL),
                     .hCursor = LoadCursor(NULL, IDC_ARROW), .lpszClassName = L"LVGLDisplay"};
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT rect = {0, 0, APP_UI_H_RES * ZOOM_PERCENT / 100, APP_UI_V_RES * ZOOM_PERCENT / 100};
    AdjustWindowRect(&rect, style, FALSE);
    HWND hwnd = RegisterClassW(&cls) ? CreateWindowW(cls.lpszClassName,
        WINDOW_TITLE, style, CW_USEDEFAULT, CW_USEDEFAULT,
        rect.right - rect.left, rect.bottom - rect.top, NULL, NULL, cls.hInstance, NULL) : NULL;
    if (!hwnd) {
        MessageBoxW(NULL, L"Cannot create simulator window.", WINDOW_TITLE, MB_ICONERROR);
        return 1;
    }
    lv_init();
    lv_tick_set_cb(ticks);
    lv_display_t *display = lv_display_create(APP_UI_H_RES, APP_UI_V_RES);
    pointer = lv_indev_create();
    if (!display || !pointer) {
        MessageBoxW(NULL, L"LVGL display or mouse initialization failed.", WINDOW_TITLE, MB_ICONERROR);
        return 1;
    }
    lv_display_set_user_data(display, hwnd);
    lv_display_set_buffers(display, frame, NULL, sizeof(frame), LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush);
    lv_indev_set_type(pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(pointer, read_pointer);
    app_ui_init();
    lv_refr_now(display);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    for (;;) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return (int)msg.wParam;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        uint32_t wait = lv_timer_handler();
        MsgWaitForMultipleObjects(0, NULL, FALSE, wait > 10 ? 10 : wait, QS_ALLINPUT);
    }
}
