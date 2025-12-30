
#include<stdlib.h>      // 匯入標準函式庫（記憶體配置、轉型、exit 等；本檔主要用到與 C I/O 相容的環境）。
#include"lru.h"         // 匯入你自訂的 LRU 介面與全域計數器（HitCnt/MissCnt）。
#include<fstream>       // C++ 檔案串流（本檔未直接使用，可移除或保留）。
#include<vector>        // C++ 動態陣列容器（本檔未直接使用，可移除或保留）。

// 主程式，argc：argument count，表示「命令列參數的個數」；argv：argument vector，是一個「字串陣列」，裡面放著每個參數的內容。
int main(int argc, char *argv[]) {
    // 將全域計數器清零。
    HitCnt = 0;
    MissCnt = 0;

    // 建一個 LRU 物件，容量取 SIZE_CACHE（= 可放入的頁數上限）。
    LRU lru_cache(SIZE_CACHE) ;

    // 檢查參數，需要 argc = 2 個項目（argv[0] = 程式名，argv[1] = 追蹤檔路徑）才能讀檔。
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <log_file_name>\n", argv[0]); // 輸出使用說明到標準錯誤。
        return -1;                                               // 以非 0 代碼結束（表示錯誤）。
    }

    // 開檔。
    FILE *log_file = fopen(argv[1], "r"); // 以 C 介面開檔；argv[1] 為輸入的追蹤檔名，唯讀模式。
    // 檢查檔案是否成功開啟。
    if (log_file == NULL){
        perror("Error opening file"); // 若失敗，用 perror 輸出系統錯誤原因。
        return -1;                    // 以非 0 代碼結束（表示錯誤）。
    }

    // 讀檔 + 模擬頁面訪問
    char phy_addr_str[256];           // 宣告緩衝字串，用來存一行的16 進位位址字串。
    unsigned long long phy_addr = 0;  // 解析後的 64 位整數（實體位址）。
    int j = 0 ;                       // 回收計數器，累積到一定數量就觸發回收。
    int cnt = 0;                      // 總存取次數（也當作遞增的「邏輯時間戳」傳給 LRU）。

    // 逐行讀字串直到 EOF。
    while (fscanf(log_file, "%s", phy_addr_str) != EOF) {
        // 以 %llx 將讀取的 16 進制字符串轉換為 64 位整數（實體位址）。
        sscanf(phy_addr_str, "%llx", &phy_addr);
        // 位址右移 12 bits 取得「實體頁框號 (PFN)」（假設 4KB page）。
        unsigned int phy_frame_num = phy_addr >> 12;
        // 除錯用：印出原字串與頁框號。
        // printf("%s %u\n", phy_addr_str, phy_frame_num);
        // 除錯用：即時顯示進度。
        // printf("%d\r\t\t\t\t\t\r", ++cnt);
        cnt++ ;
        j++ ;
        lru_cache.Accesspage(phy_frame_num, cnt) ;  // cache 有限制大小，進行一次 LRU 存取：命中則搬到頂端、未命中則插入/淘汰。


        // 每隔 2GB 的資料量執行一次淘汰機制。
        if( j == 524288) {            // 當累積存取達 524,288 次（約 2GB/4KB）時；因為 524,288 × 4 KB = 2 GB，所以設定「每處理約 2 GB 工作量就主動回收一次」。
          j = 0 ;                     // 重置回收計數器。
          lru_cache.reclaim_pages() ; // 執行背景回收（壓到容量 80% 的策略）。
        }
    }
 

    std::cout << "\nHitCnt: " << HitCnt << "  MissCnt: " << MissCnt << std::endl ;  // 用 C++ 串流印出命中/未命中次數。
    printf("Hit_Ratio = %5.4f %%\n", ((float)(HitCnt * 100) / cnt ));               // 用 C 介面印出命中率（百分比）。

    return 0;
}