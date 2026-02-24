#include "raylib.h"

// --- 解決 Windows.h 與 Raylib 衝突 ---
#define WIN32_LEAN_AND_MEAN
#define NOGDI
#define NOUSER
#include "ipc_wrapper.h"

#undef NOUSER
#include <windows.h>
#undef Rectangle
#undef CloseWindow
#undef ShowCursor
#undef DrawText
// -------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CHANNELS 10
#define HISTORY_SIZE 10000 // 增加緩衝區大小以應對高 Zoom

typedef struct {
    SharedRingBuffer* pBuf;
    HANDLE hMutex;
    HANDLE hMapFile;
    float history[HISTORY_SIZE];
    bool connected;
    float lastValue; // 用於平滑補點 (選用)
    double timeAccumulator; // 新增：用來累計時間
	double targetInterval; // 新增：存放目前生效的更新週期
} ProducerTracker;

// --- 採樣頻率單位枚舉 ---
typedef enum { UNIT_HZ, UNIT_KHZ, UNIT_MHZ, UNIT_GHZ, UNIT_SEC, UNIT_MSEC, UNIT_USEC, UNIT_NSEC } SampleUnit;
const char* UnitStrings[] = { "Hz", "KHz", "MHz", "GHz", "sec", "msec", "usec", "nsec" };

typedef struct {
    char valueStr[16];   // 輸入的數值字串
    SampleUnit unit;     // 選定的單位
    bool dropdownOpen;   // 下拉選單是否展開
} ChannelSetup;

// --- 新增 UI 狀態變數 ---
bool g_showSetupMenu = false;       // 是否顯示 Setup 下拉選單
bool g_showSetupWindow = false;     // 是否顯示 10 通道配置彈窗
ChannelSetup g_chConfigs[MAX_CHANNELS]; // 各通道配置存儲
int g_activeInputIdx = -1;          // 當前正在輸入的通道索引 (-1 代表無)

// 全域狀態
ProducerTracker g_producers[MAX_CHANNELS] = { 0 };
int g_producerCount = 1;
bool is_monitoring = false;
bool is_paused = false;
int g_zoom = 500;
int displayMode = 0;
long long g_globalFrameCount = 0; // 這是我們的「全域大時間軸」

void TryConnectProducer(int id) {
    char mapName[64], mutexName[64];
    sprintf(mapName, "Local\\MyOscilloscope_Buf_%d", id + 1);
    sprintf(mutexName, "Local\\MyOscilloscope_Mtx_%d", id + 1);

    HANDLE hMap = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, mapName);
    if (hMap) {
        g_producers[id].hMapFile = hMap;
        g_producers[id].pBuf = (SharedRingBuffer*)MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedRingBuffer));
        g_producers[id].hMutex = OpenMutexA(MUTEX_ALL_ACCESS, FALSE, mutexName);
        g_producers[id].connected = true;
        printf("Connected to CH %d\n", id + 1);
    }
}

// 核心繪圖函數：以全域 globalCount 為基準
void DrawChartAxis(Rectangle area, int chIdx, Color col, const char* title, bool drawAxis) {
    float paddingL = 70.0f;
    float paddingB = 40.0f;
    Rectangle graph = { area.x + paddingL, area.y + 10, area.width - paddingL - 20, area.height - paddingB - 10 };
    
    float dx = graph.width / (float)(g_zoom - 1);
    float dy = graph.height / 140.0f;
    float midY = graph.y + graph.height / 2.0f;

    // 計算視窗顯示的起點 (Roll Mode 邏輯)
    long long startIdx = (g_globalFrameCount < g_zoom) ? 0 : (g_globalFrameCount - g_zoom);

    if (drawAxis) {
        DrawRectangleRec(graph, (Color){ 15, 15, 17, 255 });
        DrawRectangleLinesEx(graph, 1, DARKGRAY);

        // Y 軸標籤
        DrawText(" 60", (int)area.x + 10, (int)graph.y, 18, WHITE);
        DrawText("  0", (int)area.x + 10, (int)(graph.y + graph.height/2 - 9), 18, WHITE);
        DrawText("-60", (int)area.x + 10, (int)(graph.y + graph.height - 18), 18, WHITE);

        // X 軸標籤 (所有通道對齊同一個 startIdx)
        int step = (g_zoom / 5 > 10) ? ((g_zoom / 5) / 10 * 10) : 50; 
        long long firstTickIdx = ((startIdx / step) + 1) * step;
        long long endIdx = (g_globalFrameCount < g_zoom) ? g_zoom : g_globalFrameCount;

        for (long long i = firstTickIdx; i <= endIdx; i += step) {
            float xPos = graph.x + (float)(i - startIdx) * dx;
            if (xPos <= graph.x + graph.width) {
                char xLabel[32];
                sprintf(xLabel, "%lld", i);
                DrawLine(xPos, graph.y, xPos, graph.y + graph.height, (Color){40, 40, 40, 255});
                DrawLine(xPos, graph.y + graph.height, xPos, graph.y + graph.height + 5, GRAY);
                int textW = MeasureText(xLabel, 12);
                DrawText(xLabel, xPos - textW / 2, graph.y + graph.height + 8, 12, LIGHTGRAY);
            }
        }
    }

    // 繪製波形：從當前視窗的 startIdx 畫到 g_globalFrameCount
    BeginScissorMode((int)graph.x, (int)graph.y, (int)graph.width, (int)graph.height);
    for (long long i = startIdx + 1; i <= g_globalFrameCount; i++) {
        float x1 = graph.x + (float)((i - 1) - startIdx) * dx;
        float x2 = graph.x + (float)(i - startIdx) * dx;

        float val1 = g_producers[chIdx].history[(i - 1) % HISTORY_SIZE];
        float val2 = g_producers[chIdx].history[i % HISTORY_SIZE];

        Vector2 p1 = { x1, midY - val1 * dy };
        Vector2 p2 = { x2, midY - val2 * dy };
        DrawLineEx(p1, p2, 2.0f, col);
    }
    EndScissorMode();
    DrawText(title, (int)graph.x + 5, (int)graph.y + 5, 18, col);
}

void DrawSetupWindow() {
    if (!g_showSetupWindow) return;

    // 繪製半透明背景遮罩
    DrawRectangle(0, 0, GetScreenWidth(), GetScreenHeight(), (Color){0, 0, 0, 150});
    
    // 繪製視窗本體
    Rectangle win = { 200, 100, 600, 520 };
    DrawRectangleRec(win, (Color){45, 45, 55, 255});
    DrawRectangleLinesEx(win, 2, LIGHTGRAY);
    DrawText("Sampling Rate Configuration", 220, 115, 20, SKYBLUE);

    for (int i = 0; i < MAX_CHANNELS; i++) {
        float y = 150 + i * 45.0f;
        
        // 1. 通道標籤
        DrawText(TextFormat("CH %d:", i + 1), 250, y + 5, 18, WHITE);

        // 2. 輸入框
        Rectangle inputRect = { 350, y, 100, 30 };
        DrawRectangleRec(inputRect, (g_activeInputIdx == i) ? LIGHTGRAY : GRAY);
        DrawText(g_chConfigs[i].valueStr, inputRect.x + 5, inputRect.y + 5, 18, BLACK);

        // 3. 下拉選單按鈕
        Rectangle dropRect = { 460, y, 80, 30 };
        DrawRectangleRec(dropRect, DARKGRAY);
        DrawText(UnitStrings[g_chConfigs[i].unit], dropRect.x + 5, dropRect.y + 5, 18, WHITE);
        DrawTriangle((Vector2){dropRect.x + 65, dropRect.y + 10}, 
                     (Vector2){dropRect.x + 55, dropRect.y + 10}, 
                     (Vector2){dropRect.x + 60, dropRect.y + 20}, WHITE);

        // 4. 下拉選項列表 (這部分需要在所有行畫完後再畫，避免被遮擋，此處為簡化邏輯)
        if (g_chConfigs[i].dropdownOpen) {
            for (int j = 0; j < 8; j++) {
                Rectangle itemRect = { dropRect.x, dropRect.y + (j + 1) * 30, 80, 30 };
                DrawRectangleRec(itemRect, DARKGRAY);
                if (CheckCollisionPointRec(GetMousePosition(), itemRect)) {
                    DrawRectangleLinesEx(itemRect, 1, YELLOW);
                    if (IsMouseButtonPressed(MOUSE_LEFT_BUTTON)) {
                        g_chConfigs[i].unit = (SampleUnit)j;
                        g_chConfigs[i].dropdownOpen = false;
                    }
                }
                DrawText(UnitStrings[j], itemRect.x + 5, itemRect.y + 5, 16, WHITE);
            }
        }
    }
	// --- 這裡才是正確的「畫出確認鍵」位置 ---
    Rectangle confirmBtn = { 200 + 600 - 120, 100 + 520 - 50, 100, 35 };
    bool mouseOnConfirm = CheckCollisionPointRec(GetMousePosition(), confirmBtn);
    DrawRectangleRec(confirmBtn, mouseOnConfirm ? SKYBLUE : DARKBLUE);
    DrawRectangleLinesEx(confirmBtn, 2, WHITE);
    DrawText("CONFIRM", confirmBtn.x + 12, confirmBtn.y + 10, 16, WHITE);
}


void UpdateData() {
    if (!is_monitoring || is_paused) return;

    float deltaTime = GetFrameTime();
    g_globalFrameCount++; 

    for (int i = 0; i < g_producerCount && i < MAX_CHANNELS; i++) {
        if (!g_producers[i].connected) {
            TryConnectProducer(i);
            if (g_producers[i].connected && g_producers[i].pBuf != NULL) {
                g_producers[i].pBuf->status = is_monitoring ? 1 : 0;
            }
            g_producers[i].history[g_globalFrameCount % HISTORY_SIZE] = 0.0f;
            continue;
        }

        // --- 直接使用已經「導入」的 targetInterval，不要再用 atof 了 ---
        double targetInterval = g_producers[i].targetInterval;
        if (targetInterval <= 0) targetInterval = 0.016; // 預設 60Hz 的間隔

        g_producers[i].timeAccumulator += deltaTime;

        if (g_producers[i].timeAccumulator >= targetInterval) {
            if (WaitForSingleObject(g_producers[i].hMutex, 0) == WAIT_OBJECT_0) {
                SharedRingBuffer* rb = g_producers[i].pBuf;
                if (rb->tail != rb->head) {
                    while (rb->tail != rb->head) {
                        g_producers[i].lastValue = rb->data[rb->tail];
                        rb->tail = (rb->tail + 1) % rb->capacity;
                    }
                }
                ReleaseMutex(g_producers[i].hMutex);
            }
            g_producers[i].timeAccumulator -= targetInterval;
            if (g_producers[i].timeAccumulator > targetInterval) g_producers[i].timeAccumulator = 0; 
        }
        g_producers[i].history[g_globalFrameCount % HISTORY_SIZE] = g_producers[i].lastValue;
    }
}

int main(void) {
    // 初始化通道配置
    for (int i = 0; i < MAX_CHANNELS; i++) {
        strcpy(g_chConfigs[i].valueStr, "1.0");
        g_chConfigs[i].unit = UNIT_KHZ;
        g_chConfigs[i].dropdownOpen = false;
		g_producers[i].timeAccumulator = 0.0; // 確保累計時間從 0 開始
        g_producers[i].lastValue = 0.0f;
		
		// --- 建議補上這一行，讓初始頻率與 UI 顯示一致 (1KHz = 0.001s) ---
        g_producers[i].targetInterval = 0.001;
    }
    InitWindow(1000, 700, "Scope - Total Global Sync");
    SetTargetFPS(60);

    char inputBuf[10] = "1";
    bool inputActive = false;

    while (!WindowShouldClose()) {

// --- 偵錯工具：按下 L 鍵抓取共享記憶體快照 ---
        if (IsKeyPressed(KEY_L)) {
            FILE *f = fopen("RAM.log", "w");
            if (f) {
                fprintf(f, "--- Shared Memory Snapshot (CH1) ---\n");
                if (g_producers[0].connected && g_producers[0].pBuf != NULL) {
                    SharedRingBuffer* rb = g_producers[0].pBuf;
                    fprintf(f, "Status: CONNECTED\n");
                    fprintf(f, "Head Index: %d\n", rb->head);
                    fprintf(f, "Tail Index: %d\n", rb->tail);
                    fprintf(f, "Capacity: %d\n", rb->capacity);
                    fprintf(f, "\n--- Last 20 Samples in Buffer ---\n");
                    
                    // 抓取緩衝區最後 20 個數據
                    for (int j = 0; j < 20; j++) {
                        fprintf(f, "[%d]: %.4f\n", j, rb->data[j]);
                    }
                } else {
                    fprintf(f, "Status: DISCONNECTED or NULL Pointer\n");
                    fprintf(f, "Handle: %p\n", g_producers[0].hMapFile);
                }
                fclose(f);
            }
        }





        // --- 邏輯更新 ---
        UpdateData();

        // --- UI 處理 ---
        Vector2 m = GetMousePosition();
        if (IsMouseButtonPressed(MOUSE_LEFT_BUTTON)) {
            Vector2 m = GetMousePosition();
            bool handled = false; // 新增一個標記，確保一次點擊只做一件事

            // 1. 優先處理「大視窗」內部的點擊
            if (g_showSetupWindow) {
                if (CheckCollisionPointRec(m, (Rectangle){ 200, 100, 600, 520 })) {
                    for (int i = 0; i < MAX_CHANNELS; i++) {
                        float y = 150 + i * 45.0f;
                        if (CheckCollisionPointRec(m, (Rectangle){ 350, y, 100, 30 })) g_activeInputIdx = i;
                        if (CheckCollisionPointRec(m, (Rectangle){ 460, y, 80, 30 })) g_chConfigs[i].dropdownOpen = !g_chConfigs[i].dropdownOpen;
                    }
                    handled = true; // 點擊在視窗內，處理完了
					
					// 檢查是否點擊了 CONFIRM 按鈕
                Rectangle confirmBtn = { 200 + 600 - 120, 100 + 520 - 50, 100, 35 };
					if (CheckCollisionPointRec(m, confirmBtn)) {
						// 1. 將所有設定值導入到程式變數內
						for (int i = 0; i < MAX_CHANNELS; i++) {
							double val = atof(g_chConfigs[i].valueStr);
							if (val <= 0) val = 1.0;

							double interval = 1.0;
							switch (g_chConfigs[i].unit) {
								case UNIT_HZ:   interval = 1.0 / val; break;
								case UNIT_KHZ:  interval = 1.0 / (val * 1000.0); break;
								case UNIT_MHZ:  interval = 1.0 / (val * 1000000.0); break;
								case UNIT_GHZ:  interval = 1.0 / (val * 1000000000.0); break;
								case UNIT_SEC:  interval = val; break;
								case UNIT_MSEC: interval = val / 1000.0; break;
								case UNIT_USEC: interval = val / 1000000.0; break;
								case UNIT_NSEC: interval = val / 1000000000.0; break;
							}
							g_producers[i].targetInterval = interval;
						}

						// 2. 關閉視窗
						g_showSetupWindow = false;
						g_activeInputIdx = -1;
						handled = true;
					}
                } else {
                    g_showSetupWindow = false; // 點擊視窗外
                    g_activeInputIdx = -1;
                    handled = true;
                }
            }

            // 2. 如果大視窗沒處理，處理「小選單」點擊
            if (!handled && g_showSetupMenu) {
                if (CheckCollisionPointRec(m, (Rectangle){ 360, 45, 250, 30 })) {
                    g_showSetupWindow = true;
                    g_showSetupMenu = false;
                    handled = true;
                }
            }

            // 3. 如果前面都沒處理，才處理「導覽列」按鈕
            if (!handled) {
                if (CheckCollisionPointRec(m, (Rectangle){ 110, 15, 60, 30 })) inputActive = true;
                else inputActive = false;

                if (CheckCollisionPointRec(m, (Rectangle){ 180, 15, 80, 30 })) {
                    is_monitoring = !is_monitoring;
                    for (int i = 0; i < MAX_CHANNELS; i++) {
                        if (g_producers[i].connected && g_producers[i].pBuf != NULL)
                            g_producers[i].pBuf->status = is_monitoring ? 1 : 0;
                    }
                }
                if (CheckCollisionPointRec(m, (Rectangle){ 270, 15, 80, 30 })) is_paused = !is_paused;
                if (CheckCollisionPointRec(m, (Rectangle){ 360, 15, 80, 30 })) g_showSetupMenu = !g_showSetupMenu;
                if (CheckCollisionPointRec(m, (Rectangle){ 850, 15, 130, 30 })) displayMode = !displayMode;
            }
        }

        if (inputActive) {
            int key = GetCharPressed();
            while (key > 0) {
                // 只允許數字，且限制長度為 2 位數
                if (key >= '0' && key <= '9' && strlen(inputBuf) < 2) {
                    int len = strlen(inputBuf);
                    inputBuf[len] = (char)key;
                    inputBuf[len + 1] = '\0';
                }
                key = GetCharPressed();
            }
            
            if (IsKeyPressed(KEY_BACKSPACE) && strlen(inputBuf) > 0) {
                inputBuf[strlen(inputBuf) - 1] = '\0';
            }

            // --- 關鍵防呆：限制範圍 ---
            int requestedCount = atoi(inputBuf);
            if (requestedCount > MAX_CHANNELS) {
                requestedCount = MAX_CHANNELS; // 封頂
                sprintf(inputBuf, "%d", MAX_CHANNELS);
            }
            if (requestedCount < 1) {
                g_producerCount = 1; // 至少要有一個通道，避免除以零
            } else {
                g_producerCount = requestedCount;
            }
        }


// ==========================================
// 【就在這裡插入！】請把下方的程式碼貼在 inputActive 區塊的後面
// ==========================================

if (g_showSetupWindow && g_activeInputIdx != -1) {
    int key = GetCharPressed();
    while (key > 0) {
        // 限制只能輸入數字與點，且長度不超過 10
        if (((key >= '0' && key <= '9') || key == '.') && strlen(g_chConfigs[g_activeInputIdx].valueStr) < 10) {
            int len = strlen(g_chConfigs[g_activeInputIdx].valueStr);
            g_chConfigs[g_activeInputIdx].valueStr[len] = (char)key;
            g_chConfigs[g_activeInputIdx].valueStr[len + 1] = '\0';
        }
        key = GetCharPressed();
    }

    if (IsKeyPressed(KEY_BACKSPACE)) {
        int len = strlen(g_chConfigs[g_activeInputIdx].valueStr);
        if (len > 0) g_chConfigs[g_activeInputIdx].valueStr[len - 1] = '\0';
    }
    
    // 按下 Enter 或點擊其他地方結束輸入
    if (IsKeyPressed(KEY_ENTER)) g_activeInputIdx = -1;
}



        if (GetMouseWheelMove() != 0) {
            g_zoom -= GetMouseWheelMove() * 50;
            if (g_zoom < 100) g_zoom = 100;
        }
        // --- 繪圖區 ---
        BeginDrawing();
        ClearBackground((Color){20, 20, 25, 255});

        // 1. 導覽列背景
        DrawRectangle(0, 0, 1000, 60, (Color){40, 40, 50, 255});

        // 2. CH Count 輸入框
        DrawText("CH Count:", 20, 22, 18, WHITE);
        DrawRectangleRec((Rectangle){110, 15, 60, 30}, inputActive ? LIGHTGRAY : GRAY);
        DrawText(inputBuf, 120, 20, 20, BLACK);

        // 3. START / STOP 按鈕
        DrawRectangleRec((Rectangle){180, 15, 80, 30}, is_monitoring ? RED : LIME);
        DrawText(is_monitoring ? "STOP" : "START", 195, 22, 18, WHITE);

        // 4. PAUSE 按鈕
        DrawRectangleRec((Rectangle){270, 15, 80, 30}, is_paused ? ORANGE : DARKGRAY);
        DrawText(is_paused ? "RESUME" : "PAUSE", 280, 22, 18, WHITE);

        // 5. 狀態與 Zoom 顯示
        DrawText(TextFormat("Zoom: %d", g_zoom), 370, 22, 18, WHITE);
        DrawText(TextFormat("Global Time: %lld", g_globalFrameCount), 520, 22, 18, SKYBLUE);

        // 6. 【修正點】重新畫出「顯示模式」切換按鈕
        // 根據 displayMode 的狀態改變顏色和文字
        Rectangle modeBtn = { 850, 15, 130, 30 };
        DrawRectangleRec(modeBtn, (displayMode == 0) ? DARKBLUE : DARKPURPLE);
        DrawRectangleLinesEx(modeBtn, 1, LIGHTGRAY);
        DrawText(displayMode == 0 ? "Split Mode" : "Overlay Mode", 860, 22, 18, WHITE);

        float startY = 80;
        float availableH = 700 - startY - 40;
        Color colors[] = { YELLOW, LIME, VIOLET, SKYBLUE, ORANGE, PINK };

        if (displayMode == 0) { // Split
            float h = availableH / (g_producerCount > 0 ? g_producerCount : 1);
            for (int i = 0; i < g_producerCount; i++) {
                DrawChartAxis((Rectangle){10, startY + i*h, 980, h}, i, colors[i%6], 
                              g_producers[i].connected ? TextFormat("CH %d", i+1) : "Waiting...", true);
            }
        } else { // Overlay
            DrawChartAxis((Rectangle){10, startY, 980, availableH}, 0, WHITE, "Overlay View", true);
            for (int i = 0; i < g_producerCount; i++) {
                if (g_producers[i].connected) 
                    DrawChartAxis((Rectangle){10, startY, 980, availableH}, i, colors[i%6], "", false);
            }
        }
        // 畫 Setup 按鈕與下拉選單 (蓋在波形上面)
        DrawRectangleRec((Rectangle){360, 15, 80, 30}, DARKGRAY);
        DrawText("Setup", 375, 22, 18, WHITE);

        if (g_showSetupMenu) {
            Rectangle subMenu = { 360, 45, 250, 30 };
            DrawRectangleRec(subMenu, GRAY);
            DrawRectangleLinesEx(subMenu, 1, WHITE);
            DrawText("Setup each channel sampling rate", 365, 52, 16, BLACK);
        }
        // 畫彈出視窗 (蓋在最上層，甚至蓋住導覽列)
        DrawSetupWindow();
        EndDrawing();
    }

    // 清理 (略)
    CloseWindow();
    return 0;
}