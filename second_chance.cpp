#include <iostream>                          // 引入 C++ 標準程式庫的 輸入/輸出串流，可用 std::cout、std::cin、std::endl 等。
#include <list>                              // 引入 std::list（雙向鏈結串列）容器，當作「佇列」使用（頭插、尾取）。
#include <unordered_map>                     // 雜湊表：page_id -> list<node>::iterator，用於 O(1) 查找。
#include <algorithm>                         // 引入泛用演算法（std::find, std::sort, std::remove_if…），供容器操作時使用。
#include <stdlib.h>                          // C 標準函式庫（atoi、EXIT_* 等）。
#include <string.h>                          // C 字串處理（strcmp）。
// #define MAX_ACTIVE_ANON 32768
// #define MAX_INACTIVE_ANON 98304
// #define MAX_RECENTLY_REMOVED_ANON 32768
// #define MAX_ACTIVE_FILE 65536
// #define MAX_INACTIVE_FILE 65536
// #define MAX_RECENTLY_REMOVED_FILE 65536

// default cache size total : 262144 （1GB）

// page 類型列舉：匿名頁（anonymous）& 檔案支援頁（file-backed）。
enum page_type {      
  anon,
  file_backed
};

int HitCnt, MissCnt;                   // 全域命中次數 & 未命中次數。
int Anon_hitCnt, Anon_missCnt ;        // 匿名頁命中次數 & 未命中次數。
int File_hitCnt, File_missCnt ;        // 檔案頁命中次數 & 未命中次數。
int cache_size ;                       // 記憶體大小，單一類型佇列的容量上限（由 argv[2] 指定）。

// 佇列中的節點型別（Second Chance 的頁面單位）。
struct node {                         
    unsigned long long page_id;        // page ID（此處用 PFN：實體頁框號）。
    bool reference;                    // 參考位 R-bit（最近是否被使用過）。

    // constructor（建構子）。
    node(unsigned long long a) : page_id(a), reference(0){} // 預設 R=0，新加入視為尚未被用。
};

class PageManager {
private:
    std::list<node> inactiveList_anon;  // 匿名頁的環形佇列（用 list 實作；尾端當替換點）。
    std::unordered_map<unsigned long long , std::list<node>::iterator> inactiveMap_anon;  // 匿名頁：page_id -> 對應節點 iterator 的查找表。

    std::list<node> inactiveList_file;  // 檔案頁的佇列。
    std::unordered_map<unsigned long long , std::list<node>::iterator> inactiveMap_file;  // 檔案頁：page_id -> 對應節點 iterator 的查找表。

    // 命中 page：更新 page 資料結構，給「第二次機會」將該節點的 R-bit 設為 1。
    void hit(std::list<node>& list, std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long pageId ) {
      auto it = map.find(pageId);     // 透過雜湊表 O(1) 找到節點；auto 用以自動推斷變數類型。
      it->second->reference = true;   // 將 R-bit 設為 1（表示近期使用）；second 指的是儲存 value 的 std::list<node>::iterator。
    }

    // 加入新 page：將 page 插入到佇列頭部，並更新雜湊表 unordered_map 以快速遍歷（page_id -> begin）。
    void addToList(std::list<node>& list, std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long pageId) {
        node temp(pageId) ;           // 以 pageId 建立新節點（預設 R=0）。
        list.push_front(temp);        // 放在前端，視為「最新插入」。
        map[pageId] = list.begin();   // 註冊到 map 以便之後 O(1) 查找。
    }

    // 刪除 page：將 page 從佇列中移除，且同步清除雜湊表 unordered_map 之條目。
    bool removeFromList(std::list<node>& list, std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long pageId) {
        auto it = map.find(pageId);   // 查找目標節點。
        if (it != map.end()) {        // 若存在於該清單。
            list.erase(it->second);   // 透過 iterator O(1) 從 list 移除。
            map.erase(it);            // 從 map 移除索引。
            return true;              // 成功刪除。
        }
        return false;                 // 不存在。
    }

    // 查 map：判斷該 page 是否在佇列中。
    bool inList(const std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long  pageId) {
        return map.find(pageId) != map.end();  // O(1) 存在性檢查；map.end() 是「指向 map 結尾之後的迭代器」，其中 end() 代表「不存在的下一個位置」。
    }

public:
    // 存取頁面：輸入測資並管理 page，依類型選擇對應佇列，命中則 R=1，未命中則插入；超量觸發淘汰。
    void accessPage(unsigned long long  pageId, enum page_type type ) {
        // 判斷頁面類型。
        if (type == anon) {   // 匿名頁流程。
            if (inList(inactiveMap_anon, pageId)) {   // 如果存在佇列中。
                HitCnt++;                                               // 全域命中次數 +1。
                Anon_hitCnt++;                                          // 匿名頁命中次數 +1。
                hit(inactiveList_anon, inactiveMap_anon, pageId);       // 更新頁面資料結構，將 R-bit 設 1。
                return;
            }
            else {                                    // 如果不存在佇列中。
                MissCnt++;                                              // 全域未命中次數 +1。
                Anon_missCnt++;                                         // 匿名頁未命中次數 +1。
                addToList(inactiveList_anon, inactiveMap_anon, pageId); // 將新頁面插入佇列的頭部。
                // 若超過可存放上限，按 10% 量進行淘汰機制（即時壓縮）。
                if( inactiveList_anon.size() > cache_size ) {
                  shrink(type, cache_size*0.1) ;
                }
            }
        }
        else {                // 檔案頁流程。
            if (inList(inactiveMap_file, pageId)) {   // 如果存在佇列中。
                HitCnt++;                                               // 全域命中次數 +1。
                File_hitCnt++;                                          // 檔案頁命中次數 +1。
                hit(inactiveList_file, inactiveMap_file, pageId);       // 更新頁面資料結構，將 R-bit 設 1。
                return;
            }
            else {                                    // 如果不存在佇列中。
                MissCnt++;                                              // 全域未命中次數 +1。
                File_missCnt++;                                         // 檔案頁未命中次數 +1。         
                addToList(inactiveList_file, inactiveMap_file, pageId); // 將新頁面插入佇列的頭部。
                // 若超過可存放上限，按 10% 量進行淘汰機制（即時壓縮）。
                if( inactiveList_file.size() > cache_size ) {
                  shrink(type, cache_size*0.1) ;
                }
            }
        }
    }

    // 淘汰頁面（Second Chance 核心）：從尾端檢查，R=1 就清空並搬到頭部；R=0 才真正淘汰。
    void shrink(enum page_type type, int evict) {  // evict：本次要淘汰的頁面數量。
      int round = evict ;                          // 尚須淘汰之頁數。
      // 判斷頁面類型。
      if(type == anon) {                 // 匿名頁流程。
            // 淘汰頁面直到淘汰數量達標或佇列為空。
            while(round != 0 && !inactiveList_anon.empty()) {
                // 查看佇列最後一個 page 是否使用過，即取佇列尾端（最久未處理）作為替換候選。
                auto base_it = std::prev(inactiveList_anon.end()) ;
                
                if( base_it->reference ){   // 若該頁 R=1：有使用過，給「第二次機會」。
                    removeFromList(inactiveList_anon, inactiveMap_anon, base_it->page_id);   // 從佇列尾部移除。
                    addToList(inactiveList_anon, inactiveMap_anon, base_it->page_id);        // 再重新插回佇列頭部，保持 R 預設為 0。
                }
                else {                      // 若該頁 R=0：近期未使用過，真正淘汰。
                    removeFromList(inactiveList_anon, inactiveMap_anon, base_it->page_id);   // 從佇列尾部移除。
                    round--;                                                                 // 尚須淘汰之頁數 -1。
                }
            }
      }
      else if(type == file_backed) {     // 檔案頁流程。
            // 淘汰頁面直到淘汰數量達標或佇列為空。
            while( round != 0 && !inactiveList_file.empty()) {
                // 查看佇列最後一個 page 是否使用過，即取佇列尾端（最久未處理）作為替換候選。
                auto base_it = std::prev(inactiveList_file.end()) ;

                if(base_it->reference){     // 若該頁 R=1：有使用過，給「第二次機會」。
                    removeFromList(inactiveList_file, inactiveMap_file, base_it->page_id);   // 從佇列尾部移除。
                    addToList(inactiveList_file, inactiveMap_file, base_it->page_id);        // 再重新插回佇列頭部，保持 R 預設為 0。 
                }
                else {                      // 若該頁 R=0：近期未使用過，真正淘汰。
                    removeFromList(inactiveList_file, inactiveMap_file, base_it->page_id) ;   // 從佇列尾部移除。
                    round--;                                                                  // 尚須淘汰之頁數 -1。
                }
            }
      }
    }

    // 目前匿名頁的佇列大小。
    int anon_size(){
      return inactiveList_anon.size() ;
    }

    // 目前檔案頁的佇列大小（用於背景回收門檻）。
    int file_backed_size(){
      return inactiveList_file.size() ;
    }
}; 

int main(int argc, char* argv[]) {
    PageManager manager;              // 建立頁面管理器（含兩個佇列）。
    HitCnt = 0;                       // 初始化總命中次數。
    MissCnt = 0;                      // 初始化總未命中次數。

    // 檢查參數，需要 argc = 3 個項目（argv[0] = 程式名，argv[1] = 追蹤檔路徑，argv[2] = cache_size）。
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <log_file_name> [anon_cache_size] [file_cache_size]\n", argv[0]);  // 輸出使用說明到標準錯誤。
        return -1;                                                                                    // 參數不足則退出。
    }

    // 將 terminal 中第三個 input 作為要設定的 cache size 大小。
    cache_size = atoi(argv[2]);            // 將字串轉為整數，作為單一類別佇列容量上限。

    // 以 C 介面開檔；argv[1] 為輸入的追蹤檔名，唯讀模式。
    FILE* log_file = fopen(argv[1], "r");  
    // 檢查檔案是否成功開啟。
    if (log_file == NULL) {
        perror("Error opening file");      // 若失敗，用 perror 輸出系統錯誤原因。
        return -1;                         // 以非 0 代碼結束（表示錯誤）。
    }

    char phy_addr_str[256];           // 暫存測資中 physical address（十六進位字串）的 buffer。
    char folio_type_str[256];         // 暫存測資中 page type 字串的 buffer。
    unsigned long long phy_addr = 0;  // 整數化後的實體位址。

    int cnt = 0;                      // 讀入總次數（若需要當時間戳可擴充）。
    int total = 0;                    // 另一個總計（顯示/除錯用途）。
    int anon_total = 0;               // 匿名頁累計（顯示/除錯）。
    int file_total = 0;               // 檔案頁累計（顯示/除錯）。
    int anon_cnt = 0;                 // 匿名頁背景回收的計數器。
    int file_cnt = 0;                 // 檔案頁背景回收的計數器。

    // 逐行一次讀入兩欄「位址（16 進位）」+「頁面類型（字串）」。
    while (fscanf(log_file, "%s %s", phy_addr_str, folio_type_str) != EOF) {
        sscanf(phy_addr_str, "%llx", &phy_addr);     // 將讀取的 16 進制字符串轉換為 64 位整數（實體位址）。
        unsigned int phy_frame_num = phy_addr >> 12; // 右移 12 取得 PFN（4KB page 假設）。
        
        cnt++;    // 讀入總次數 +1。
        // printf("%d\r\t\t\t\t\t\r", total);
        total++;  // 總計 +1。

        // 判斷頁面類型，只接受 "anonymous" 或 "file-backed"；strcmp 用於比較兩個字串，相等則回傳 0。
        if (strcmp(folio_type_str, "anonymous") == 0 || strcmp(folio_type_str, "file-backed") == 0) {
            if (strcmp(folio_type_str, "anonymous") == 0) { // 若為匿名頁。
                anon_cnt++;                                      // 匿名頁計數 +1（背景回收用）。
                anon_total++;                                    // 匿名頁總計 +1。
                manager.accessPage(phy_frame_num, anon);         // 送入 Second Chance 模擬（匿名佇列）。
            } else {                                        // 若為檔案頁。
                file_cnt++;                                      // 檔案頁計數 +1（背景回收用）。
                file_total++;                                    // 檔案頁總計 +1。
                manager.accessPage(phy_frame_num, file_backed);  // 送入 Second Chance 模擬（檔案佇列）。
            }
        } 
        else { // 有些測資有問題，跳過該測資
            cnt--;    // 讀入總次數 -1。
            total--;  // 總計 -1。
            continue;
        }

        // 匿名頁：每隔 2GB（524,288 筆）的資料量執行一次淘汰機制（背景回收）。
        if (anon_cnt == 524288) {
            anon_cnt = 0;   // 重置匿名頁背景回收的計數器。
            // 若使用量超過 80% 上限。
            if(manager.anon_size() >= cache_size*0.8) {
                int evict = manager.anon_size() - cache_size*0.8;         // 超標的頁數。
                manager.shrink(anon,evict);                               // 淘汰回到 80%。
            }
        }

        // 檔案頁：每隔 2GB（524,288 筆）的資料量執行一次淘汰機制（背景回收）。
        if (file_cnt == 524288) {
            file_cnt = 0;   // 重置檔案頁背景回收的計數器。
            // 若使用量超過 80% 上限。
            if(manager.file_backed_size() >= cache_size*0.8) {
                int evict = manager.file_backed_size() - cache_size*0.8;  // 超標的頁數。
                manager.shrink(file_backed,evict);                        // 淘汰回到 80%。
            }
        }
    }

    // 印出命中數與未命中數。
    std::cout << "\nHitCnt: " << HitCnt << "\nMissCnt: " << MissCnt;
    std::cout << "\nFILE_HitCnt: " << File_hitCnt << "\nFILE_MissCnt: " << File_missCnt;
    std::cout << "\nANON_HitCnt: " << Anon_hitCnt << "\nANON_MissCnt: " << Anon_missCnt;

    // 計算命中率。
    printf("\nHit Ratio = %5.4f %%\n", ((float)(HitCnt * 100) / (HitCnt + MissCnt)));
    printf("\nFILE Hit Ratio = %5.4f %%\n", ((float)(File_hitCnt * 100) / (File_hitCnt + File_missCnt)));
    printf("\nAnon Hit Ratio = %5.4f %%\n", ((float)(Anon_hitCnt * 100) / (Anon_hitCnt + Anon_missCnt)));
    return 0;
}
