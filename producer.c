#include <windows.h>
#include <stdio.h>
#include <math.h>
#include "ipc_wrapper.h"

int main(int argc, char* argv[]) {
    // 預設 ID 為 1
    int id = (argc > 1) ? atoi(argv[1]) : 1;
    
    char mapName[64], mtxName[64];
    sprintf(mapName, "Local\\MyOscilloscope_Buf_%d", id);
    sprintf(mtxName, "Local\\MyOscilloscope_Mtx_%d", id);

    // 1. 建立共享記憶體
    HANDLE hMap = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(SharedRingBuffer), mapName);
    if (!hMap) { printf("Could not create mapping: %d\n", GetLastError()); return 1; }

    SharedRingBuffer* rb = (SharedRingBuffer*)MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedRingBuffer));
    
    // 2. 建立 Mutex
    HANDLE hMtx = CreateMutexA(NULL, FALSE, mtxName);

    // 3. 初始化緩衝區
    rb->head = 0;
    rb->tail = 0;
    rb->capacity = 1000; // 必須與 ipc_wrapper.h 定義一致
    rb->status = 0;      // 初始設為停止

    printf("Producer CH %d is running...\n", id);
    printf("Mapping: %s\nMutex: %s\n", mapName, mtxName);

    float angle = 0.0f;
	int lastStatus = -1; // 確保這行在 while 之前宣告
    while (1) {
		// 當狀態從 0 變 1 或 1 變 0 時印出訊息
        if (rb->status != lastStatus) {
            printf("Status changed: %s\n", rb->status ? "RUNNING" : "STOPPED");
            lastStatus = rb->status;
        }
        // 只有在消費者按下 START (status 為 1) 時才產生數據
        if (rb->status) {
            if (WaitForSingleObject(hMtx, INFINITE) == WAIT_OBJECT_0) {
                // 產生正弦波數據
                float value = sinf(angle) * 50.0f;
                // 模擬一點隨機雜訊讓波形更真實
                value += ((float)rand() / RAND_MAX) * 2.0f;

                // 寫入環形緩衝
                rb->data[rb->head] = value;
                rb->head = (rb->head + 1) % rb->capacity;

                ReleaseMutex(hMtx);
            }
            // 不同的 ID 頻率稍微不同，方便辨識
            angle += 0.1f * id; 
        } else {
            // 如果沒在監控，重置角度，讓下次開始時從 0 開始
            angle = 0;
        }

        // 控制產速，大約每秒 60 點，與螢幕刷新同步
        Sleep(16); 
    }

    UnmapViewOfFile(rb);
    CloseHandle(hMap);
    CloseHandle(hMtx);
    return 0;
}