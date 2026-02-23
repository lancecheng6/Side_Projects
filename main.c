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
} ProducerTracker;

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

void UpdateData() {
    if (!is_monitoring || is_paused) return;

    // 1. 全域時間前進
    g_globalFrameCount++;

    for (int i = 0; i < g_producerCount && i < MAX_CHANNELS; i++) {
        if (!g_producers[i].connected) {
            TryConnectProducer(i);
            // 如果還是沒連線，這時候才補 0 (這是你要求的起始零位線)
            g_producers[i].history[g_globalFrameCount % HISTORY_SIZE] = 0.0f;
            continue;
        }

        // --- 關鍵修正點：獲取最新數據 ---
        if (g_producers[i].pBuf != NULL) {
            g_producers[i].pBuf->status = 1;
            
            if (WaitForSingleObject(g_producers[i].hMutex, 0) == WAIT_OBJECT_0) {
                SharedRingBuffer* rb = g_producers[i].pBuf;
                
                if (rb->tail != rb->head) {
                    // 有新數據：抓取最新的一筆
                    float latestValue = 0.0f;
                    while (rb->tail != rb->head) {
                        latestValue = rb->data[rb->tail];
                        rb->tail = (rb->tail + 1) % rb->capacity;
                    }
                    g_producers[i].lastValue = latestValue; // 更新最後紀錄值
                } 
                // 如果 (rb->tail == rb->head)，代表這幀生產者還沒產出新點
                // 此時我們不做任何事，g_producers[i].lastValue 會保持上一次的值
                
                ReleaseMutex(g_producers[i].hMutex);
            }
        }
        
        // 永遠將「最後一個有效值」存入當前的全域時間點
        // 這樣波型就會是連續的，不會出現掉到 0 的尖刺
        g_producers[i].history[g_globalFrameCount % HISTORY_SIZE] = g_producers[i].lastValue;
    }
}

int main(void) {
    InitWindow(1000, 700, "Scope - Total Global Sync");
    SetTargetFPS(60);

    char inputBuf[10] = "1";
    bool inputActive = false;

    while (!WindowShouldClose()) {
        // --- 邏輯更新 ---
        UpdateData();

        // --- UI 處理 ---
        Vector2 m = GetMousePosition();
        if (IsMouseButtonPressed(MOUSE_LEFT_BUTTON)) {
            inputActive = CheckCollisionPointRec(m, (Rectangle){110, 15, 60, 30});
            if (CheckCollisionPointRec(m, (Rectangle){180, 15, 80, 30})) {
                is_monitoring = !is_monitoring;
                if (is_monitoring) {
                    g_globalFrameCount = 0; // 按下 START 全域重置
                    for(int i=0; i<MAX_CHANNELS; i++) {
                        memset(g_producers[i].history, 0, sizeof(float)*HISTORY_SIZE);
                    }
                }
            }
            if (CheckCollisionPointRec(m, (Rectangle){270, 15, 80, 30})) is_paused = !is_paused;
            if (CheckCollisionPointRec(m, (Rectangle){850, 15, 130, 30})) displayMode = !displayMode;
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
        EndDrawing();
    }

    // 清理 (略)
    CloseWindow();
    return 0;
}