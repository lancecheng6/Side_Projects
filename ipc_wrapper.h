#ifndef IPC_WRAPPER_H
#define IPC_WRAPPER_H

#include <windows.h>
#include <stdio.h>

// 定義共享記憶體的結構
// 確保所有程式（UI 與 Producer）看到的結構大小與順序完全一致
typedef struct {
    int head;           // 環形緩衝區的頭索引
    int tail;           // 環形緩衝區的尾索引
    int capacity;       // 緩衝區總容量
    int status;         // 控制狀態：0 為待命 (Standby), 1 為運行 (Running)
    float data[2048];   // 存放波形數據的陣列
} SharedRingBuffer;

// --- 輔助函數 ---

// 打開或建立共享記憶體
static inline HANDLE OpenSHM(int id) {
    char name[64];
    sprintf(name, "Local\\MySignalBuffer_%d", id);
    // 使用 CreateFileMappingA 而非 OpenFileMappingA
    // 這樣不論該記憶體是否已存在，都能成功獲取控制權
    return CreateFileMappingA(
        INVALID_HANDLE_VALUE, 
        NULL, 
        PAGE_READWRITE, 
        0, 
        sizeof(SharedRingBuffer), 
        name
    );
}

// 將共享記憶體映射到目前的進程空間
static inline SharedRingBuffer* MapSHM(HANDLE hMapFile) {
    if (hMapFile == NULL) return NULL;
    return (SharedRingBuffer*)MapViewOfFile(
        hMapFile, 
        FILE_MAP_ALL_ACCESS, 
        0, 
        0, 
        sizeof(SharedRingBuffer)
    );
}

// 打開或建立互斥鎖 (Mutex)
static inline HANDLE OpenMtx(int id) {
    char name[64];
    sprintf(name, "Local\\MySignalMutex_%d", id);
    // 使用 CreateMutexA，若已存在則會回傳現有物件的控制權
    return CreateMutexA(NULL, FALSE, name);
}

#endif // IPC_WRAPPER_H