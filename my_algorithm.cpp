

#include<stdlib.h>
#include"my_algorithm.h"
#include<fstream>
#include<vector>


int main(int argc, char *argv[]) {
    HitCnt = 0;
    MissCnt = 0;
    

    LRU lru_cache(SIZE_CACHE) ;



    // 檢查參數
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <log_file_name>\n", argv[0]);
        return -1;
    } // if()

    // 開檔
    FILE *log_file = fopen(argv[1], "r");
    if (log_file == NULL){
        perror("Error opening file");
        return -1;
    } //if()

    // 讀檔 + 模擬頁面訪問
    char phy_addr_str[256];
    unsigned long long phy_addr = 0;
    int j = 0 ;

    int cnt = 0;
    while (fscanf(log_file, "%s", phy_addr_str) != EOF) {
        // 將讀取的16進制字符串轉換為整數
        sscanf(phy_addr_str, "%llx", &phy_addr);
        // 輸出轉換後的整數
        unsigned long long phy_frame_num = phy_addr >> 12;
        cnt++ ;
        lru_cache.Accesspage(phy_frame_num, cnt) ;         // cache有限制大小
        j++ ;

        if( j == 524288 ) {
          j = 0 ;
          lru_cache.reclaim_pages_v2() ;

        }

    } // while()
    lru_cache.rebuild_lru_stack() ;




    std::cout << "\nHitCnt: " << HitCnt << "  MissCnt: " << MissCnt << "  Refault: " << refault << std::endl ;
    std::cout << "\n Total: " << cnt << std::endl ;
    printf("Hit_Ratio = %5.4f %%\n", ((float)(HitCnt * 100) / cnt ));

    return 0;
}