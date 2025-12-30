#include <stdio.h>                       // C 標準 I/O：fopen/fscanf/printf 等。
#include <stdlib.h>                      // C 標準庫：malloc/free/atoi 等。
#include <string.h>                      // C 字串處理：strcmp/sscanf 等。
#include <map>                           // C++ std::map：用於 page → index 映射（各型別分開一份）。

#define clock_array_hit 1                // 常數：命中回傳值。
#define clock_array_miss 0               // 常數：未命中回傳值。
#define clock_len 131072                 // 總「時鐘槽」數（兩類型共用，後續各用一半）。

// page 類型列舉：匿名頁（anonymous）& 檔案支援頁（file-backed）。
enum page_type {
    anon,
    file_backed
};

// 佇列中的節點型別（Second Chance 的頁面單位）。
struct node {
    unsigned long long int page;      // page ID（此處用 PFN：實體頁框號）。
    int reference;                    // 參考位 R-bit（最近是否被使用過）。
};

struct node* clock_array_anon[clock_len/2];   // 匿名頁：時鐘陣列（大小=clock_len/2）。
struct node* clock_array_file[clock_len/2];   // 檔案頁：時鐘陣列（大小=clock_len/2）。

int clock_array_point_index_anon = 0;         // 匿名頁指針（clock hand）索引。
int clock_array_point_index_file = 0;         // 檔案頁指針（clock hand）索引。

int init_index_anon = 0 ;                     // 匿名頁初始化填入位置（線性遞增）。
int init_index_file = 0 ;                     // 檔案頁初始化填入位置（線性遞增）。
long hit = 0;                                 // 全域命中計數。
long miss = 0;                                // 全域未命中計數。

std::map<unsigned long long int, int> page_map_anon;  // 匿名頁：PFN → 槽位索引，用來加速查找頁面。
std::map<unsigned long long int, int> page_map_file;  // 檔案頁：PFN → 槽位索引，用來加速查找頁面。

// 初始化匿名頁時鐘陣列：配置節點並清 0。
void init_clock_array_anon() {
    for (int i = 0; i < clock_len / 2; i++) {
        clock_array_anon[i] = (struct node*)malloc(sizeof(struct node));    // 配一格。
        clock_array_anon[i]->page = 0;                                      // page = 0 代表空槽。
        clock_array_anon[i]->reference = 0;                                 // 初始化 R-bit = 0。
    }
}

// 初始化檔案頁時鐘陣列：配置節點並清 0。
void init_clock_array_file() {
    for (int i = 0; i < clock_len / 2 ; i++) {
        clock_array_file[i] = (struct node*)malloc(sizeof(struct node));    // 配一格。
        clock_array_file[i]->page = 0;                                      // page = 0 代表空槽。
        clock_array_file[i]->reference = 0;                                 // 初始化 R-bit = 0。
    }
}

// 插入/存取一頁。
int insert_page(unsigned long long int page, enum page_type type) {
    std::map<unsigned long long int, int>& page_map = (type == anon) ? page_map_anon : page_map_file;             // 依類型選對應 map（PFN → 索引）。
    struct node** clock_array = (type == anon) ? clock_array_anon : clock_array_file;                             // 依類型選對應時鐘陣列。
    int& clock_array_point_index = (type == anon) ? clock_array_point_index_anon : clock_array_point_index_file;  // 依類型選指針索引（clock hand）。
    int& init_index = (type == anon) ? init_index_anon : init_index_file;                                         // 依類型選初始化遞增索引。
    
    // 使用 map 加速搜尋：檢查該頁面是否已經存在，若頁面已存在視為 Hit，僅把 R-bit 設 1。
    if (page_map.find(page) != page_map.end()) {
        clock_array[page_map[page]]->reference = 1;    // 更新該頁面的 reference，設 R-bit = 1。
        hit++;                                         // 全域命中計數 +1。
        return clock_array_hit;                        // 回傳命中（define clock_array_hit 1）。
    }

    // 使用 map 加速搜尋：檢查該頁面是否已經存在，若頁面不存在，且還有空槽，直接放入。
    int isRemainSpace = 0;                             // 標記是否找到空槽。
    int i;
    if( init_index != clock_len/2) {                   // 尚未掃到陣列尾端。
        for (i = init_index; i < clock_len / 2; i++) {
            init_index++;                              // 遞增初始化索引（一路推進，不回頭）。
            if (clock_array[i]->page == 0) {           // 找到空槽。
                isRemainSpace = 1;                     // 標記找到空槽。
                break;                                 // 中斷迴圈。
            }
        }
        
        if (isRemainSpace) {                           // 若有空槽可放（isRemainSpace = 1）。
            clock_array[i]->page = page;               // 設定其 PFN。
            clock_array[i]->reference = 1;             // 新放入之頁面，給一次機會（R-bit = 1）。
            page_map[page] = i;                        // map 登記：PFN → 槽位，更新 map 記錄頁面的索引。
            miss++;                                    // 全域未命中計數 +1，因為原本不存在。
            return clock_array_miss;                   // 回傳未命中（define clock_array_miss 0）。
        }
    }

    // 若空間已滿，無空槽可放：執行 Second Chance 置換，更新 map，刪除舊頁並插入新頁。
    while (clock_array[clock_array_point_index]->reference != 0) {                  // R = 1 就執行清 0，直到找到 R=0 才能替換。
        clock_array[clock_array_point_index]->reference--;                          // 這行等效把 R 從 1 清為 0。
        clock_array_point_index = (clock_array_point_index + 1) % (clock_len / 2);  // 指針順時針前進。
    }

    page_map.erase(clock_array[clock_array_point_index]->page);   // 刪除舊 PFN 的索引。
    clock_array[clock_array_point_index]->page = page;            // 覆蓋為新 PFN。
    page_map[page] = clock_array_point_index;                     // 登記新 PFN → 槽位，即更新 map 記錄頁面的索引。
    miss++;                                                       // 全域未命中計數 +1，因為原本不存在。
    clock_array[clock_array_point_index]->reference = 1;          // 新放入之頁面，給一次機會（R-bit = 1）。
    return clock_array_miss;                                      // 回傳未命中（define clock_array_miss 0）。
}

int main(int argc, char *argv[]) {
    FILE *file;                        // 輸入追蹤檔指標。
    char buffer[20];                   // 暫存測資中 physical address（十六進位字串）的 buffer。
    char folio_type_str[256];          // 暫存測資中 page type 字串的 buffer（"anonymous"/"file-backed"）。
    unsigned long long int hexValue;   // 轉為 64 位整數，即整數化後的實體位址。
    enum page_type type;               // 解析後的型態。
    int cnt = 0 ;                      // 讀入筆數（進度/測試用途）。

    init_clock_array_anon();           // 初始化匿名頁時鐘陣列（配置、清 0）。
    init_clock_array_file();           // 初始化檔案頁時鐘陣列（配置、清 0）。

    // 檢查參數，需要 argc = 2 個項目（argv[0] = 程式名，argv[1] = 追蹤檔路徑檔名）。
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <log_file_name>\n", argv[0]);   // 輸出使用說明到標準錯誤。
        return -1;                                                 // 參數不足則退出。
    }

    // 以 C 介面開檔；argv[1] 為輸入的追蹤檔名，唯讀模式。
    file = fopen(argv[1], "r");
    // 檢查檔案是否成功開啟。
    if (file == NULL) {
        perror("Error opening file");   // 若失敗，用 perror 輸出系統錯誤原因。
        return 1;                       // 以非 0 代碼結束（表示錯誤）。
    }

    // 逐行一次讀入兩欄「位址（16 進位）」+「頁面類型（字串）」。
    while (fscanf(file, "%s %s", buffer, folio_type_str) != EOF) {
        sscanf(buffer, "%llx", &hexValue);               // 將讀取的 16 進制字符串轉換為 64 位整數（實體位址）。
        unsigned long long int page = hexValue >> 12;    // 右移 12 取得 PFN（4KB page 假設）。
        cnt++ ;                                          // 讀入總次數 +1。
        
        // 判斷頁面類型，只接受 "anonymous" 或 "file-backed"；strcmp 用於比較兩個字串，相等則回傳 0。
        if (strcmp(folio_type_str, "anonymous") == 0) {
            type = anon;
        } else if (strcmp(folio_type_str, "file-backed") == 0) {
            type = file_backed;
        } else {
            continue;                                    // 有問題的其他字串 → 丟掉/跳過此筆。
        }

        insert_page(page, type);        // 執行 Second Chance 存取。

        if( cnt == 1000000 ) {          // 每百萬筆可做週期性處理。
            cnt = 0 ;
            // printf("hi\n") ;
        }
    }

    // 關檔
    fclose(file);

    long total = miss + hit;                                         // 總存取次數 = miss + hit。
    printf("miss: %ld, hit: %ld, total: %ld\n", miss, hit, total);   // 印出未命中、數命中數、總存取次數。
    printf("hit ratio %f%%\n", ((double)hit * 100.0f / total));      // 計算命中率。
    return 0;
}
