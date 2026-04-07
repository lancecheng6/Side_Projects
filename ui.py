import os
import pyray as rl
import ctypes
import mmap
from ctypes.wintypes import HANDLE, DWORD, BOOL

# --- Windows Native Mutex API ---
kernel32 = ctypes.windll.kernel32
kernel32.CreateMutexW.restype = HANDLE
kernel32.CreateMutexW.argtypes = [ctypes.c_void_p, BOOL, ctypes.c_wchar_p]
kernel32.WaitForSingleObject.restype = DWORD
kernel32.WaitForSingleObject.argtypes = [HANDLE, DWORD]
kernel32.ReleaseMutex.restype = BOOL
kernel32.ReleaseMutex.argtypes = [HANDLE]

WAIT_OBJECT_0 = 0x00000000

class SharedRingBuffer(ctypes.Structure):
    _fields_ = [
        ("head", ctypes.c_int),
        ("tail", ctypes.c_int),
        ("capacity", ctypes.c_int),
        ("status", ctypes.c_int),
        ("response", ctypes.c_int),
        ("data", ctypes.c_float * 20000)
    ]

MAX_CHANNELS = 10
HISTORY_SIZE = 100000 # 儲存長歷史資料以應對高頻率

class ProducerTracker:
    def __init__(self, ch_id):
        self.ch_id = ch_id
        self.history = [0.0] * HISTORY_SIZE
        self.history_head = 0
        self.shm = None
        self.rb = None
        self.mtx = None
        self.connected = False

# --- 全域狀態 ---
g_producers = [ProducerTracker(i + 1) for i in range(MAX_CHANNELS)]
g_producerCount = 1
is_monitoring = False
is_paused = False
g_zoom = 500
displayMode = 0

# --- Trigger 狀態 ---
g_triggerChannel = 0
g_triggerMode = 0
g_triggerThreshold = 0.0
g_trigger_found_at = 0
last_trigger_val = 0.0

g_showSetupMenu = False
g_showTriggerWindow = False
g_selectedTriggerCh_Temp = 0
g_triggerMode_Temp = 0
g_triggerThresholdStr_Temp = "0.0"
g_thresholdActive = False
g_triggerDropdownOpen_Temp = False

def save_trigger_settings():
    with open("trigger_config.txt", "w") as f:
        f.write(f"{g_triggerChannel} {g_triggerMode} {g_triggerThreshold}")

def load_trigger_settings():
    global g_triggerChannel, g_triggerMode, g_triggerThreshold, g_triggerThresholdStr_Temp
    if os.path.exists("trigger_config.txt"):
        try:
            with open("trigger_config.txt", "r") as f:
                parts = f.read().split()
                if len(parts) >= 3:
                    g_triggerChannel = int(parts[0])
                    g_triggerMode = int(parts[1])
                    g_triggerThreshold = float(parts[2])
                    g_triggerThresholdStr_Temp = f"{g_triggerThreshold:.2f}"
        except Exception:
            pass

def try_connect_producer(tracker):
    map_name = f"Local\\MySignalBuffer_{tracker.ch_id}"
    mtx_name = f"Local\\MySignalMutex_{tracker.ch_id}"
    try:
        tracker.shm = mmap.mmap(-1, ctypes.sizeof(SharedRingBuffer), tagname=map_name)
        tracker.rb = SharedRingBuffer.from_buffer(tracker.shm)
        tracker.mtx = kernel32.CreateMutexW(None, False, mtx_name)
        tracker.connected = True
        print(f"Connected to CH {tracker.ch_id}")
    except Exception:
        tracker.connected = False

def update_data():
    global last_trigger_val, g_trigger_found_at, is_monitoring

    if not is_monitoring or is_paused:
        # 當停止監控時，將所有連線的 status 歸 0
        if not is_monitoring:
            for tracker in g_producers:
                if tracker.connected and tracker.rb:
                    tracker.rb.status = 0
        return

    # 組合 Global Status Bitmask
    global_status = 1  # bit 0
    for i in range(1, g_producerCount + 1):
        global_status |= (1 << i)

    # 推播狀態並輪巡提取資料
    for i in range(MAX_CHANNELS):
        tracker = g_producers[i]
        if not tracker.connected:
            try_connect_producer(tracker)
            
        if tracker.connected and tracker.rb:
            tracker.rb.status = global_status

            # 只輪巡啟動的通道
            if i < g_producerCount:
                if kernel32.WaitForSingleObject(tracker.mtx, 0) == WAIT_OBJECT_0:
                    head = tracker.rb.head
                    if head > 0:
                        # 將 Producer 的緩衝資料搬移至 UI History
                        for j in range(head):
                            val = tracker.rb.data[j]
                            tracker.history[tracker.history_head] = val
                            
                            # 進行硬體級 Trigger 檢測 (確保抓到穿越瞬間)
                            if i == g_triggerChannel:
                                if g_triggerMode == 1 and last_trigger_val < g_triggerThreshold <= val:
                                    g_trigger_found_at = tracker.history_head
                                elif g_triggerMode == 2 and last_trigger_val > g_triggerThreshold >= val:
                                    g_trigger_found_at = tracker.history_head
                                last_trigger_val = val

                            tracker.history_head = (tracker.history_head + 1) % HISTORY_SIZE

                        # 回傳 Ack (填入對應的 response bit)
                        tracker.rb.response |= (1 << tracker.ch_id)

                    kernel32.ReleaseMutex(tracker.mtx)

def draw_chart_axis(area, ch_idx, color, title, draw_axis):
    padding_l = 70.0
    padding_b = 40.0
    graph = rl.Rectangle(area.x + padding_l, area.y + 10, area.width - padding_l - 20, area.height - padding_b - 10)

    dx = graph.width / max(1, g_zoom - 1)
    dy = graph.height / 140.0
    mid_y = graph.y + graph.height / 2.0

    tracker = g_producers[ch_idx]

    # 決定視圖起點
    if g_triggerMode == 0:  # Roll Mode
        start_idx = (tracker.history_head - g_zoom) % HISTORY_SIZE
    else:  # Trigger Mode (Locked Frame)
        start_idx = g_trigger_found_at

    if draw_axis:
        rl.draw_rectangle_rec(graph, rl.Color(15, 15, 17, 255))
        rl.draw_rectangle_lines_ex(graph, 1, rl.DARKGRAY)
        rl.draw_text(" 60", int(area.x) + 10, int(graph.y), 18, rl.WHITE)
        rl.draw_text("  0", int(area.x) + 10, int(graph.y + graph.height/2 - 9), 18, rl.WHITE)
        rl.draw_text("-60", int(area.x) + 10, int(graph.y + graph.height - 18), 18, rl.WHITE)

    # 繪製波形 (Python 端效能優化：降採樣繪圖)
    rl.begin_scissor_mode(int(graph.x), int(graph.y), int(graph.width), int(graph.height))
    step = max(1, g_zoom // 2000)
    
    for i in range(1, g_zoom, step):
        idx1 = (start_idx + i - step) % HISTORY_SIZE
        idx2 = (start_idx + i) % HISTORY_SIZE

        x1 = graph.x + (i - step) * dx
        x2 = graph.x + i * dx

        val1 = tracker.history[idx1]
        val2 = tracker.history[idx2]

        p1 = rl.Vector2(x1, mid_y - val1 * dy)
        p2 = rl.Vector2(x2, mid_y - val2 * dy)
        rl.draw_line_ex(p1, p2, 2.0, color)

    rl.end_scissor_mode()
    rl.draw_text(title, int(graph.x) + 5, int(graph.y) + 5, 18, color)

def draw_trigger_window():
    global g_showTriggerWindow, g_selectedTriggerCh_Temp, g_triggerMode_Temp
    global g_triggerThresholdStr_Temp, g_thresholdActive, g_triggerDropdownOpen_Temp
    global g_triggerChannel, g_triggerMode, g_triggerThreshold

    if not g_showTriggerWindow: return

    rl.draw_rectangle(0, 0, rl.get_screen_width(), rl.get_screen_height(), rl.Color(0, 0, 0, 150))
    win = rl.Rectangle(150, 120, 700, 450)
    rl.draw_rectangle_rec(win, rl.Color(240, 240, 240, 255))
    rl.draw_rectangle_lines_ex(win, 3, rl.BLACK)
    rl.draw_text("Trigger Channel & Mode Selection", int(win.x + win.width/2 - 160), int(win.y + 20), 22, rl.BLACK)

    # 通道選擇
    for i in range(10):
        row, col = i // 5, i % 5
        box = rl.Rectangle(win.x + 50 + col * 130, win.y + 80 + row * 80, 30, 30)

        if rl.check_collision_point_rec(rl.get_mouse_position(), box) and rl.is_mouse_button_pressed(rl.MOUSE_BUTTON_LEFT):
            g_selectedTriggerCh_Temp = -1 if g_selectedTriggerCh_Temp == i else i

        rl.draw_rectangle_lines_ex(box, 2, rl.BLACK)
        if g_selectedTriggerCh_Temp == i:
            rl.draw_rectangle(int(box.x + 5), int(box.y + 5), 20, 20, rl.BLACK)
        rl.draw_text(f"CH{i + 1}", int(box.x + 40), int(box.y + 5), 20, rl.BLACK)

    # 模式選擇
    drop_rect = rl.Rectangle(win.x + 50, win.y + 320, 280, 50)
    can_select = (g_selectedTriggerCh_Temp != -1)
    line_color = rl.BLACK if can_select else rl.LIGHTGRAY
    rl.draw_rectangle_lines_ex(drop_rect, 2, line_color)

    modes = ["Auto/Roll", "Rising Edge", "Falling Edge"]
    mode_text = modes[g_triggerMode_Temp] if can_select else "Select Mode"
    rl.draw_text(mode_text, int(drop_rect.x + 20), int(drop_rect.y + 15), 20, line_color)

    if can_select:
        if rl.check_collision_point_rec(rl.get_mouse_position(), drop_rect) and rl.is_mouse_button_pressed(rl.MOUSE_BUTTON_LEFT):
            g_triggerDropdownOpen_Temp = not g_triggerDropdownOpen_Temp

        if g_triggerDropdownOpen_Temp:
            for j in range(3):
                item = rl.Rectangle(drop_rect.x, drop_rect.y + 50 + j * 40, drop_rect.width, 40)
                rl.draw_rectangle_rec(item, rl.WHITE)
                rl.draw_rectangle_lines_ex(item, 1, rl.BLACK)
                if rl.check_collision_point_rec(rl.get_mouse_position(), item):
                    rl.draw_rectangle_rec(item, rl.LIGHTGRAY)
                    if rl.is_mouse_button_pressed(rl.MOUSE_BUTTON_LEFT):
                        g_triggerMode_Temp = j
                        g_triggerDropdownOpen_Temp = False
                rl.draw_text(modes[j], int(item.x + 20), int(item.y + 10), 18, rl.BLACK)

    # Threshold 輸入
    thresh_rect = rl.Rectangle(win.x + 400, win.y + 320, 120, 50)
    rl.draw_text("Threshold", int(thresh_rect.x), int(thresh_rect.y - 30), 20, rl.BLACK)
    rl.draw_rectangle_rec(thresh_rect, rl.WHITE if g_thresholdActive else rl.LIGHTGRAY)
    rl.draw_rectangle_lines_ex(thresh_rect, 2, rl.BLACK)
    rl.draw_text(g_triggerThresholdStr_Temp, int(thresh_rect.x + 10), int(thresh_rect.y + 15), 20, rl.BLACK)
    rl.draw_text("V", int(thresh_rect.x + 130), int(thresh_rect.y + 15), 20, rl.BLACK)

    if rl.is_mouse_button_pressed(rl.MOUSE_BUTTON_LEFT):
        g_thresholdActive = rl.check_collision_point_rec(rl.get_mouse_position(), thresh_rect)

    if g_thresholdActive:
        key = rl.get_char_pressed()
        while key > 0:
            char = chr(key)
            if (char.isdigit() or char in '.-') and len(g_triggerThresholdStr_Temp) < 10:
                g_triggerThresholdStr_Temp += char
            key = rl.get_char_pressed()
        
        if rl.is_key_pressed(rl.KeyboardKey.KEY_BACKSPACE) and len(g_triggerThresholdStr_Temp) > 0:
            g_triggerThresholdStr_Temp = g_triggerThresholdStr_Temp[:-1]
        if rl.is_key_pressed(rl.KeyboardKey.KEY_ENTER):
            g_thresholdActive = False

    # 確認按鈕
    confirm_btn = rl.Rectangle(win.x + win.width - 150, win.y + win.height - 70, 110, 45)
    if rl.check_collision_point_rec(rl.get_mouse_position(), confirm_btn) and rl.is_mouse_button_pressed(rl.MOUSE_BUTTON_LEFT):
        g_triggerChannel = g_selectedTriggerCh_Temp
        g_triggerMode = g_triggerMode_Temp
        try:
            g_triggerThreshold = float(g_triggerThresholdStr_Temp)
        except ValueError:
            g_triggerThreshold = 0.0
        g_showTriggerWindow = False
        g_thresholdActive = False

    rl.draw_rectangle_lines_ex(confirm_btn, 2, rl.BLACK)
    rl.draw_text("CONFIRM", int(confirm_btn.x + 20), int(confirm_btn.y + 15), 16, rl.BLACK)

def main():
    global g_producerCount, is_monitoring, is_paused, g_zoom, displayMode
    global g_showSetupMenu, g_showTriggerWindow
    global g_selectedTriggerCh_Temp, g_triggerMode_Temp

    rl.init_window(1000, 700, b"Scope - Precise Synchronization")
    load_trigger_settings()
    rl.set_target_fps(60)

    input_buf = "1"
    input_active = False

    while not rl.window_should_close():
        update_data()

        mouse = rl.get_mouse_position()
        if rl.is_mouse_button_pressed(rl.MOUSE_BUTTON_LEFT):
            handled = False

            if g_showTriggerWindow:
                handled = True # Trigger Window 自己管點擊

            if not handled and g_showSetupMenu:
                menu_rect = rl.Rectangle(360, 45, 250, 30)
                if rl.check_collision_point_rec(mouse, menu_rect):
                    g_showTriggerWindow = True
                    g_showSetupMenu = False
                    g_selectedTriggerCh_Temp = g_triggerChannel
                    g_triggerMode_Temp = g_triggerMode
                    handled = True
                else:
                    g_showSetupMenu = False
                    handled = True

            if not handled:
                input_active = rl.check_collision_point_rec(mouse, rl.Rectangle(110, 15, 60, 30))

                if rl.check_collision_point_rec(mouse, rl.Rectangle(180, 15, 80, 30)):
                    is_monitoring = not is_monitoring
                    # 每次啟動，清空歷史與 Ring Buffer
                    if is_monitoring:
                        for tracker in g_producers:
                            tracker.history_head = 0
                            tracker.history = [0.0] * HISTORY_SIZE
                            if tracker.connected and tracker.rb:
                                tracker.rb.head = 0
                                tracker.rb.response = 0

                if rl.check_collision_point_rec(mouse, rl.Rectangle(270, 15, 80, 30)):
                    is_paused = not is_paused
                if rl.check_collision_point_rec(mouse, rl.Rectangle(360, 15, 80, 30)):
                    g_showSetupMenu = not g_showSetupMenu
                if rl.check_collision_point_rec(mouse, rl.Rectangle(850, 15, 130, 30)):
                    displayMode = not displayMode

        if input_active:
            key = rl.get_char_pressed()
            while key > 0:
                char = chr(key)
                if char.isdigit() and len(input_buf) < 2:
                    input_buf += char
                key = rl.get_char_pressed()

            if rl.is_key_pressed(rl.KeyboardKey.KEY_BACKSPACE) and len(input_buf) > 0:
                input_buf = input_buf[:-1]

            try:
                g_producerCount = max(1, min(int(input_buf), MAX_CHANNELS))
            except ValueError:
                g_producerCount = 1

        wheel = rl.get_mouse_wheel_move()
        if wheel != 0:
            g_zoom = max(100, min(HISTORY_SIZE, g_zoom - int(wheel * 50)))

        rl.begin_drawing()
        rl.clear_background(rl.Color(20, 20, 25, 255))

        rl.draw_rectangle(0, 0, 1000, 60, rl.Color(40, 40, 50, 255))
        rl.draw_text("CH Count:", 20, 22, 18, rl.WHITE)
        rl.draw_rectangle_rec(rl.Rectangle(110, 15, 60, 30), rl.LIGHTGRAY if input_active else rl.GRAY)
        rl.draw_text(input_buf, 120, 20, 20, rl.BLACK)

        rl.draw_rectangle_rec(rl.Rectangle(180, 15, 80, 30), rl.RED if is_monitoring else rl.LIME)
        rl.draw_text("STOP" if is_monitoring else "START", 195, 22, 18, rl.WHITE)

        rl.draw_rectangle_rec(rl.Rectangle(270, 15, 80, 30), rl.ORANGE if is_paused else rl.DARKGRAY)
        rl.draw_text("RESUME" if is_paused else "PAUSE", 280, 22, 18, rl.WHITE)

        rl.draw_text(f"Zoom: {g_zoom}", 480, 22, 18, rl.WHITE)

        mode_btn = rl.Rectangle(850, 15, 130, 30)
        rl.draw_rectangle_rec(mode_btn, rl.DARKBLUE if displayMode == 0 else rl.DARKPURPLE)
        rl.draw_rectangle_lines_ex(mode_btn, 1, rl.LIGHTGRAY)
        rl.draw_text("Split Mode" if displayMode == 0 else "Overlay Mode", 860, 22, 18, rl.WHITE)

        # 繪製圖表
        start_y = 80
        avail_h = 700 - start_y - 40
        colors = [rl.YELLOW, rl.LIME, rl.VIOLET, rl.SKYBLUE, rl.ORANGE, rl.PINK]

        if displayMode == 0:
            h = avail_h / max(1, g_producerCount)
            for i in range(g_producerCount):
                title = f"CH {i+1}" if g_producers[i].connected else "Waiting..."
                draw_chart_axis(rl.Rectangle(10, start_y + i*h, 980, h), i, colors[i % 6], title, True)
        else:
            draw_chart_axis(rl.Rectangle(10, start_y, 980, avail_h), 0, rl.WHITE, "Overlay View", True)
            for i in range(g_producerCount):
                if g_producers[i].connected:
                    draw_chart_axis(rl.Rectangle(10, start_y, 980, avail_h), i, colors[i % 6], "", False)

        rl.draw_rectangle_rec(rl.Rectangle(360, 15, 80, 30), rl.DARKGRAY)
        rl.draw_text("Setup", 375, 22, 18, rl.WHITE)

        if g_showSetupMenu:
            sub_menu = rl.Rectangle(360, 45, 250, 30)
            rl.draw_rectangle_rec(sub_menu, rl.GRAY)
            rl.draw_rectangle_lines_ex(sub_menu, 1, rl.WHITE)
            rl.draw_text("Trigger Settings", 365, 52, 16, rl.BLACK)

        draw_trigger_window()
        rl.end_drawing()

    save_trigger_settings()
    rl.close_window()

if __name__ == "__main__":
    main()