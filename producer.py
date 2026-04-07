import sys
import time
import math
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
INFINITE = 0xFFFFFFFF

# --- 共享記憶體結構 ---
class SharedRingBuffer(ctypes.Structure):
    _fields_ = [
        ("head", ctypes.c_int),
        ("tail", ctypes.c_int),
        ("capacity", ctypes.c_int),
        ("status", ctypes.c_int),    # bit 0: Global Active, bit N: CH N Active
        ("response", ctypes.c_int),  # bit N: CH N Response Ack
        ("data", ctypes.c_float * 20000) # 擴大緩衝以應付 10kHz 頻率
    ]

def main():
    ch_id = int(sys.argv[1]) if len(sys.argv) > 1 else 1

    map_name = f"Local\\MySignalBuffer_{ch_id}"
    mtx_name = f"Local\\MySignalMutex_{ch_id}"

    # 使用 Windows-specific File Mapping (mmap 搭配 fd=-1)
    buf_size = ctypes.sizeof(SharedRingBuffer)
    shm = mmap.mmap(-1, buf_size, tagname=map_name)
    rb = SharedRingBuffer.from_buffer(shm)

    # 初始化 (假設由啟動的第一個實體初始化)
    rb.head = 0
    rb.tail = 0
    rb.capacity = 20000
    rb.status = 0
    rb.response = 0

    hMtx = kernel32.CreateMutexW(None, False, mtx_name)

    print(f"Producer CH {ch_id} running...")
    print(f"Mapping: {map_name} | Mutex: {mtx_name}")

    angle = 0.0
    freq = 10000.0  # 目標頻率：10kHz
    t0 = time.perf_counter()
    last_status = -1

    while True:
        # 印出狀態改變
        if rb.status != last_status:
            print(f"Status changed: {bin(rb.status)}")
            last_status = rb.status

        # 檢查 bit 0 (全域狀態)
        if (rb.status & 1) == 0:
            time.sleep(0.01)
            t0 = time.perf_counter()
            angle = 0.0
            continue

        # 檢查 bit N (專屬頻道狀態)
        if (rb.status & (1 << ch_id)) == 0:
            time.sleep(0.01)
            t0 = time.perf_counter()
            angle = 0.0
            continue

        t1 = time.perf_counter()
        dt = t1 - t0
        samples_to_gen = int(dt * freq)

        if samples_to_gen > 0:
            if kernel32.WaitForSingleObject(hMtx, INFINITE) == WAIT_OBJECT_0:
                # 檢查 UI 是否送出 response (bit N)
                if (rb.response & (1 << ch_id)) != 0:
                    rb.head = 0  # 將 index 設定為 0
                    rb.response &= ~(1 << ch_id)  # 清除 response 標記

                # 生成資料並放入 Buffer
                for _ in range(samples_to_gen):
                    if rb.head < rb.capacity:
                        # 模擬波形與雜訊
                        noise = (ctypes.windll.msvcrt.rand() % 100) / 50.0
                        val = math.sin(angle) * 50.0 + noise
                        rb.data[rb.head] = val
                        rb.head += 1
                        angle += 0.1 * ch_id
                    else:
                        break # 保護機制：等待 UI 讀取並發送 response

                kernel32.ReleaseMutex(hMtx)
            t0 += samples_to_gen / freq
        else:
            time.sleep(0.001)

if __name__ == "__main__":
    main()