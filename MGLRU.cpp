#include<stdlib.h>   // 引入 stdlib：提供 atoi() 等函式。
#include"MGLRU.h"    // 引入 MGLRU 的 header 檔（包含 class 定義與全域變數）。
#include<fstream>    // 引入 fstream（雖然這支檔案主要用 C 的 FILE* 操作，但 fstream 可供擴充）。
#include<vector>     // 引入 std::vector（這裡沒直接用到，可視為保留）。

// main 函式：整個模擬程式的入口點，負責讀 trace 檔並餵給 MGLRU。
int main(int argc, char *argv[]) {
    HitCnt = 0;                       // 初始化總命中次數。
    MissCnt = 0;                      // 初始化總未命中次數。
    
    // 檢查參數，需要 argc = 3 個項目（argv[0] = 程式名，argv[1] = 追蹤檔路徑，argv[2] = cache_size）。
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <log_file_name>\n", argv[0]);  // 輸出使用說明到標準錯誤（只顯示 log_file_name，cache_size 由你自行約定）。
        return -1;                                                // 參數不足則退出。
    }
    
    // 以 C 介面開檔；argv[1] 為輸入的追蹤檔名，唯讀模式。
    FILE *log_file = fopen(argv[1], "r");
    // 檢查檔案是否成功開啟。
    if (log_file == NULL){
        perror("Error opening file");      // 若失敗，用 perror 輸出系統錯誤原因。
        return -1;                         // 以非 0 代碼結束（表示錯誤）。
    }
    
    // 讀取 cache size：argv[2] 用 atoi 轉成整數。
    MGLRU lru_cache(atoi(argv[2]));

    char phy_addr_str[256];           // 準備讀檔用的字串緩衝區：暫存測資中實體位址（十六進位字串）的 buffer。
    char folio_type_str[256];         // 讀 folio 類型字串：暫存測資中 page type 字串的 buffer（"anonymous" 或 "file-backed"）。
    unsigned long long phy_addr = 0;  // 用來存放整數化後的 64-bit 實體位址。

    int cnt = 0;                      // 統計有效（被接受）的 trace 行數（用來每 524288 筆 shrink）。
    int total = 0;                    // 總共處理的有效頁面數，用於計算 Hit Ratio。
    int anon_cnt = 0;                 // 匿名頁背景回收的計數器（若之後要做分開 shrink，可用）。
    int file_cnt = 0;                 // 檔案頁背景回收的計數器（若之後要做分開 shrink，可用）。

    // 逐行一次讀入兩欄「位址（16 進位）」+「頁面類型（字串）」。
    while (fscanf(log_file, "%s %s", phy_addr_str, folio_type_str) != EOF) {
        sscanf(phy_addr_str, "%llx", &phy_addr);      // 將讀取的 16 進制字串轉換為 unsigned long long 64 位整數（實體位址）。
        unsigned int phy_frame_num = phy_addr >> 12;  // 右移 12 bits（2^12 = 4096），取得 PFN（4KB page 假設）。

        // cnt 與 total 統計這次嘗試處理的頁數。
        cnt++;
        total++;

        // 判斷頁面類型，只接受 "anonymous" 或 "file-backed" 兩種合法 folio_type；strcmp 用於比較兩個字串，相等則回傳 0。
        if (strcmp(folio_type_str, "anonymous") == 0 || strcmp(folio_type_str, "file-backed") == 0) {
            if (strcmp(folio_type_str, "anonymous") == 0){
                anon_cnt++;
                lru_cache.access_page(phy_frame_num, cnt, anon);         // 呼叫 MGLRU 模擬存取該頁：type = anon。
            }
            else{
                file_cnt++;
                lru_cache.access_page(phy_frame_num, cnt, file_backed);  // 呼叫 MGLRU 模擬存取該頁：type = file_backed。
            }
        }
        else {
            // 若遇到其他類型（例如不相關的紀錄），則撤銷這次計數。  
            cnt--;
            total--;  
            // 並且跳過該行，繼續讀下一行。
            continue;
        }

        // 每當處理的有效頁數 cnt 達到 524288（約 2GB 資料量），執行一次 shrink。
        if (cnt == 524288) {
            // lru_cache.try_to_reclaim_pages(full,60);  // 原本可能是 try_to_reclaim_pages(full,60)，現在改為 shrink()。
            lru_cache.shrink();
            cnt = 0;  // 重置 cnt，重新開始計算下一個 524,288。
        }
    }

    // 輸出目前 MGLRU 記錄的 max_seq 與各類型的 min_seq，方便檢查世代分佈。
    printf("%llu        %llu \n", lru_cache.get_max_seq(), lru_cache.get_min_anon_seq());
    printf("%llu        %llu \n", lru_cache.get_max_seq(), lru_cache.get_min_file_seq());

    // std::cout << "\nHitCnt: " << HitCnt << "\nMissCnt: " << MissCnt << std::endl ;
    // printf("Hit_Ratio = %5.4f %%\n", ((float)(HitCnt * 100) / total ));

    // 印出命中數與未命中數。
    std::cout << "\nHitCnt: " << HitCnt << "\nMissCnt: " << MissCnt;
    std::cout << "\nFILE_HitCnt: " << File_hitCnt << "\nFILE_MissCnt: " << File_missCnt;
    std::cout << "\nANON_HitCnt: " << Anon_hitCnt << "\nANON_MissCnt: " << Anon_missCnt;

    // 計算命中率。
    printf("\nHit Ratio = %5.4f %%\n", ((float)(HitCnt * 100) / (HitCnt + MissCnt)));
    printf("\nFILE Hit Ratio = %5.4f %%\n", ((float)(File_hitCnt * 100) / (File_hitCnt + File_missCnt)));
    printf("\nAnon Hit Ratio = %5.4f %%\n", ((float)(Anon_hitCnt * 100) / (Anon_hitCnt + Anon_missCnt)));

    return 0;  // main 正常結束，回傳 0。
}