#include <iostream>                          // 引入 C++ 標準程式庫的 輸入/輸出串流，可用 std::cout、std::cin、std::endl 等。
#include <list>                              // 引入 std::list 雙向鏈結串列，作 Active/Inactive 容器。
#include <unordered_map>                     // 雜湊表：page_id -> list<node>::iterator，用於 O(1) 查找。
#include <algorithm>                         // 引入泛用演算法（std::find, std::sort, std::remove_if…），供容器操作時使用。
#include <stdlib.h>                          // C 標準函式庫（atoi、FILE* 等）。
#include <string.h>                          // C 字串處理（strcmp）。
// #define MAX_ACTIVE_ANON 32768
// #define MAX_INACTIVE_ANON 98304
// #define MAX_RECENTLY_REMOVED_ANON 32768
// #define MAX_ACTIVE_FILE 65536
// #define MAX_INACTIVE_FILE 65536
// #define MAX_RECENTLY_REMOVED_FILE 65536

// default cache size total : 262144  (1GB)

// page 類型列舉：匿名頁（anonymous）& 檔案支援頁（file-backed）。
enum page_type {
  anon,
  file_backed
};

int HitCnt, MissCnt;                   // 全域命中次數 & 未命中次數。
int Anon_hitCnt, Anon_missCnt ;        // 匿名頁命中次數 & 未命中次數。
int File_hitCnt, File_missCnt ;        // 檔案頁命中次數 & 未命中次數。
int cache_size ;                       // 記憶體大小，單一類型佇列的容量上限（由 argv[2] 指定）。

// 單一頁面節點（放在 list 裡）。
struct node {                         
    unsigned long long page_id;        // page ID（此處用 PFN：實體頁框號）。
    bool reference;                    // 參考位 R-bit（最近是否被使用過）。

    // constructor（建構子）。
    node(unsigned long long a) : page_id(a), reference(0){} // 預設 R=0，新加入視為尚未被用。
};

// 管理四條 LRU 鏈（anon/file × active/inactive）與「剛移除」列表。
class PageManager {
private:
    // 匿名頁的三條鏈與其對應 map
    std::list<node> activeList_anon;       // 匿名頁 Active 清單（較熱）。
    std::list<node> inactiveList_anon;     // 匿名頁 Inactive 清單（較冷，優先回收）。
    std::list<node> recentlyRemoved_anon;  // 匿名頁 Recently-Removed（ghost/歷史，當前未使用）。
    std::unordered_map<unsigned long long , std::list<node>::iterator> activeMap_anon;     // 匿名頁：page_id -> active list 位置。
    std::unordered_map<unsigned long long , std::list<node>::iterator> inactiveMap_anon;   // 匿名頁：page_id -> inactive list 位置。
    std::unordered_map<unsigned long long , std::list<node>::iterator> removedMap_anon;    // 匿名頁：page_id -> recently-removed 位置。

    // 檔案頁的三條鏈與其對應 map
    std::list<node> activeList_file;
    std::list<node> inactiveList_file;
    std::list<node> recentlyRemoved_file;
    std::unordered_map<unsigned long long , std::list<node>::iterator> activeMap_file;
    std::unordered_map<unsigned long long , std::list<node>::iterator> inactiveMap_file;
    std::unordered_map<unsigned long long , std::list<node>::iterator> removedMap_file;

    // 命中：只將該 page 的 reference 設為 true，不搬動（成本較低）。
    void hit(std::list<node>& list, std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long pageId) {
      auto it = map.find(pageId);     // 透過雜湊表 O(1) 找到該 page 所在節點；auto 用以自動推斷變數類型。
      it->second->reference = true;   // 將 R-bit 設為 1（表示近期使用）；second 指的是儲存 value 的 std::list<node>::iterator。
    }

    // 插入：將 page 插入到佇列的頭部（視為最新），並更新 unordered_map 以快速遍歷。
    void addToList(std::list<node>& list, std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long pageId) {
        node temp(pageId);            // 以 pageId 建立新節點（預設 R=0）。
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

    // 查 map：透過其對應 map，判斷該 page 是否在佇列中。
    bool inList(const std::unordered_map<unsigned long long , std::list<node>::iterator>& map, unsigned long long  pageId) {
        return map.find(pageId) != map.end();    // O(1) 存在性檢查；map.end() 是「指向 map 結尾之後的迭代器」，其中 end() 代表「不存在的下一個位置」。
    }

public:
    // 存取頁面：輸入測資並管理 page，依類型選擇對應佇列，命中則 R=1，未命中則插入；超量觸發淘汰。
    void accessPage(unsigned long long  pageId, enum page_type type ) {
        // 判斷頁面類型。
        if (type == anon) {   // 匿名頁流程。
            if (inList(activeMap_anon, pageId)) {   // 1) 在 Active（anon）命中：將 R=1，不搬動（可選擇：搬到 Active 頭部）。
                HitCnt++;                                                         // 全域命中次數 +1。
                Anon_hitCnt++;                                                    // 匿名頁命中次數 +1。
                hit(activeList_anon,activeMap_anon, pageId);                      // 更新頁面資料結構，將 R-bit 設 1。
                // removeFromList(activeList_anon, activeMap_anon, pageId);       // 若要「搬到 active 頭」，要先刪除舊位置。
                // addToList(activeList_anon, activeMap_anon, pageId);            // 再插入新位置，才不會造成 list 裡有兩份同樣的頁面，而 map 的 iterator 仍指向舊位置，導致資料結構錯亂。
                return;
            }
            if (inList(inactiveMap_anon, pageId)) {   // 2) 在 Inactive（anon）命中：將 R=1；不搬動（可選擇：升級到 Active 頭部）。
                HitCnt++;                                                         // 全域命中次數 +1。
                Anon_hitCnt++;                                                    // 匿名頁命中次數 +1。
                hit(inactiveList_anon, inactiveMap_anon, pageId);                 // 更新頁面資料結構，將 R-bit 設 1。
                // removeFromList(inactiveList_anon, inactiveMap_anon, pageId);   // 若要「搬到 inactive 頭」，要先刪除舊位置。
                // addToList(activeList_anon, activeMap_anon, pageId);            // 再插入新位置，才不會造成 list 裡有兩份同樣的頁面，而 map 的 iterator 仍指向舊位置，導致資料結構錯亂。
                return;
            }
            // if (inList(removedMap_anon, pageId)) {  // 3) 在 recentlyRemoved_anon（ghost）命中：「被回收過但最近曾出現的頁面」代表回溫 → 視為 Miss 並重新載入。
            //     MissCnt++;                                                     // 全域未命中次數 +1；因為要重載，故仍算 Miss。
            //     hit(recentlyRemoved_anon, removedMap_anon, pageId);            // R=1 但無意義，因為 ghost 的節點 是一個「已經不存在記憶體的 page」的虛擬紀錄（page_id 而已）。
            //     removeFromList(recentlyRemoved_anon, removedMap_anon, pageId); // 從 ghost 移除。
            //     addToList(activeList_anon, activeMap_anon, pageId);            // 載回 active。
            //     // 若 act + inact 已超過 cache 容量可存放上限。
            //     if(activeList_anon.size() + inactiveList_anon.size() > cache_size) {
            //       shrink(type, cache_size*0.1);                                // 執行淘汰 10% 機制。
            //     }
            // }
            else {                                     // 4) 完全不在任何清單：真正 Miss，放入 Inactive（anon）。
                MissCnt++;                                                        // 全域未命中次數 +1。
                Anon_missCnt++;                                                   // 匿名頁未命中次數 +1。
                addToList(inactiveList_anon, inactiveMap_anon, pageId);           // 新頁插入 Inactive 頭部。
                // 若 act + inact 已超過 cache 容量可存放上限。
                if(activeList_anon.size() + inactiveList_anon.size() >= cache_size) {
                  shrink(type, cache_size*0.1);                                   // 執行淘汰 10% 機制。
                }
            }
        } 
        else{                 // 檔案頁流程。 
            if (inList(activeMap_file, pageId)) {   // 1) 在 Active（file）命中：將 R=1，不搬動（可選擇：搬到 Active 頭部）。
                HitCnt++;
                File_hitCnt++;
                hit(activeList_file, activeMap_file, pageId);
                // removeFromList(activeList_file, activeMap_file, pageId);
                // addToList(activeList_file, activeMap_file, pageId);
                return;
            }
            if (inList(inactiveMap_file, pageId)) {  // 2) 在 Inactive（file）命中：將 R=1；不搬動（可選擇：升級到 Active 頭部）。
                HitCnt++;
                File_hitCnt++;
                hit(inactiveList_file, inactiveMap_file, pageId);
                // removeFromList(inactiveList_file, inactiveMap_file, pageId);
                // addToList(activeList_file, activeMap_file, pageId);
                return;
            }
            // if (inList(removedMap_file, pageId)) { // 3) 在 recentlyRemoved_file（ghost）命中：「被回收過但最近曾出現的頁面」代表回溫 → 視為 Miss 並重新載入。
            //     MissCnt++;
            //     hit(recentlyRemoved_file, removedMap_file, pageId);
            //     removeFromList(recentlyRemoved_file, removedMap_file, pageId);
            //     addToList(activeList_file, activeMap_file, pageId);
            //     // 若 act + inact 已超過 cache 容量可存放上限。
            //     if(activeList_file.size() + inactiveList_file.size() > cache_size) {
            //       shrink(type, cache_size*0.1) ;
            //     }
            // } 
            else {                                     // 4) 完全不在任何清單：真正 Miss，放入 Inactive（file）。
                MissCnt++;
                File_missCnt++;
                addToList(inactiveList_file, inactiveMap_file, pageId);
                if( activeList_file.size() + inactiveList_file.size() >= cache_size ) {
                  shrink(type, cache_size*0.1) ;
                }
            }
        }

        // 下列被註解的區塊：限制 recentlyRemoved_file 大小避免無限增長，並嘗試做 balance/shrink。
        // while (recentlyRemoved_file.size() > cache_size / 4) {
        //   auto base_it = std::prev(recentlyRemoved_file.end()) ;
        //   // int pageId = recentlyRemoved_file.back().page_id;
        //   removeFromList(recentlyRemoved_file, removedMap_file, base_it->page_id);
        // }
        // balance(type);                     // 可能原先希望主動維持 act/inact 比例。
        // shrink(type, cache_size*0.1) ;     // 或每次 access 後都做一點回收。
    }

    // 淘汰頁面：回收 evict 個頁面（從 Inactive 優先）；必要時先把一些 Active 降級到 Inactive。
    void shrink(enum page_type type, int evict) {     // evict：本次要淘汰的頁面數量。
      int round = evict ;   // 尚須回收之頁數。
      // 判斷頁面類型。
      if(type == anon) {                 // 匿名頁流程。
        retry_shrink_act_anon:  shrink_active(type);           // 先將一些 Active 頁面移至 Inactive，以補充可回收池。   
        
        // 從 Inactive（anon）尾端開始回收頁面，直到淘汰數量達標（round=0）或 Inactive List 為空。
        while(round != 0 && !inactiveList_anon.empty()) {
          auto base_it = std::prev(inactiveList_anon.end());   // 查看佇列最後一個 page 是否使用過，即取 Inactive List 尾端（最久未處理）作為替換候選。

          if(base_it->reference){         // 若該頁 R=1：近期有使用過，升級到 Active。
              removeFromList(inactiveList_anon, inactiveMap_anon, base_it->page_id);      // 先從 Inactive 尾端移除。
              addToList(activeList_anon, activeMap_anon, base_it->page_id);               // 升回 Active 頭（給機會）。
          }
          else {                          // 若該頁 R=0：近期未使用過，視為冷頁 → 直接回收。
              removeFromList(inactiveList_anon, inactiveMap_anon, base_it->page_id);      // 從 Inactive 尾端移除。
              // addToList(recentlyRemoved_anon, removedMap_anon, base_it->page_id);      // 如需 ghost 回收桶機制，這裡可加入到 ghost 頭部。
              round--;                                                                    // 成功回收 1 頁，尚須淘汰之頁數 -1。
          }
        }
        
        // 若還沒回收夠，且 Inactive 已經空、Active 尚有頁 → 再做一次 Active 降級到 Inactive（goto）。
        if( round != 0 && inactiveList_anon.empty() && !activeList_anon.empty() )
          goto retry_shrink_act_anon ;
      }
      else if(type == file_backed) {     // 檔案頁流程。
        retry_shrink_act_file:  shrink_active(type);           // 先將一些 Active 頁面移至 Inactive，以補充可回收池。  
        
        // 從 Inactive（file）尾端開始回收頁面，直到淘汰數量達標（round=0）或 Inactive List 為空。
        while(round != 0 && !inactiveList_file.empty()) {
          auto base_it = std::prev(inactiveList_file.end());   // 查看佇列最後一個 page 是否使用過，即取 Inactive List 尾端（最久未處理）作為替換候選。

          if(base_it->reference){         // 若該頁 R=1：近期有使用過，升級到 Active。
            removeFromList(inactiveList_file, inactiveMap_file, base_it->page_id);      // 先從 Inactive 尾端移除。
            addToList(activeList_file, activeMap_file, base_it->page_id);               // 升回 Active 頭（給機會）。
          }
          else {                          // 若該頁 R=0：近期未使用過，視為冷頁 → 直接回收。
            removeFromList(inactiveList_file, inactiveMap_file, base_it->page_id);      // 從 Inactive 尾端移除。
            round--;                                                                    // 成功回收 1 頁，尚須淘汰之頁數 -1。
          }
        }
        
        // 若還沒回收夠，且 Inactive 已經空、Active 尚有頁 → 再做一次 Active 降級到 Inactive（goto）。
        if( round != 0 && inactiveList_file.empty() && !activeList_file.empty() )
          goto retry_shrink_act_file ;
      }
    }

    // shrink_active：將一批 Active 尾端頁依 reference 決定去向，給機會或降級至 Inactive 佇列。
    void shrink_active(enum page_type type) {
      if(type == anon) {
          int round = cache_size * 0.1;    // 設定要搬移多少頁面，目前是一次搬移 10% 的容量。
          // 從 Active（anon）尾端開始回收頁面，直到淘汰數量達標（round=0）或 Active List 為空。
          while( round != 0  && !activeList_anon.empty()) {
            auto base_it = std::prev(activeList_anon.end());   // 查看佇列最後一個 page 是否使用過，即取 Active List 尾端（最久未處理）作為替換候選。
          
            if(base_it->reference){         // 若該頁 R=1：近期有使用過，直接從尾端抽出，插回 Active 頭部（保持在 Active）。
              removeFromList(activeList_anon, activeMap_anon, base_it->page_id);      // 從 Active 尾端移除。
              addToList(activeList_anon, activeMap_anon, base_it->page_id);           // 重新插回 Active 頭部。
            }
            else {                          // 若該頁 R=0：近期未使用過，降級到 Inactive → 等待回收。
              removeFromList(activeList_anon, activeMap_anon, base_it->page_id);      // 從 Active 尾端移除。
              addToList(inactiveList_anon, inactiveMap_anon, base_it->page_id);       // 降級到 Inactive 頭部。
            }          
            round--;                                                                  // 成功搬移 1 頁，尚須搬移之頁數 -1。
          }
      }   
      else if(type == file_backed) {
        int round = cache_size *0.1;    // 設定要搬移多少頁面，目前是一次搬移 10% 的容量。
        // 從 Active（file）尾端開始回收頁面，直到淘汰數量達標（round=0）或 Active List 為空。
        while( round != 0  && !activeList_file.empty()) {
          auto base_it = std::prev(activeList_file.end());   // 查看佇列最後一個 page 是否使用過，即取 Active List 尾端（最久未處理）作為替換候選。
        
          if(base_it->reference){         // 若該頁 R=1：近期有使用過，直接從尾端抽出，插回 Active 頭部（保持在 Active）。
            removeFromList(activeList_file, activeMap_file, base_it->page_id);      // 從 Active 尾端移除。
            addToList(activeList_file, activeMap_file, base_it->page_id);           // 重新插回 Active 頭部。
          }
          else {                          // 若該頁 R=0：近期未使用過，降級到 Inactive → 等待回收。
            removeFromList(activeList_file, activeMap_file, base_it->page_id);      // 從 Active 尾端移除。
            addToList(inactiveList_file, inactiveMap_file, base_it->page_id);       // 降級到 Inactive 頭部。
          }           
          round--;                                                                  // 成功搬移 1 頁，尚須搬移之頁數 -1。
        }
      }   
    }

    // // balance：限制各清單大小，讓 active / inactive / recentlyRemoved 這三個 list 的大小都不要超過 cache_size / 4；必要時互相搬移或刪除 ghost。
    // void balance(enum page_type type) {
    //     if (type == anon) {     // 匿名頁流程。
    //         while (activeList_anon.size() > cache_size / 4) {
    //             // auto list_iter = activeList_anon.rbegin();       // 同下行功能：取得 Active List 的尾端元素，但用 list_iter 來指向它。【反向迭代器】
    //             auto base_it = std::prev(activeList_anon.end());    // 查看佇列最後一個 page 是否使用過，即取 Active List 尾端（最久未處理）作為替換候選。【一般迭代器】
    //             if(base_it->reference){         // 若該頁 R=1：近期有使用過，直接從尾端抽出，插回 Active 頭部（保持在 Active）。
    //                 removeFromList(activeList_anon, activeMap_anon, base_it->page_id);      // 從 Active 尾端移除。
    //                 addToList(activeList_anon, activeMap_anon, base_it->page_id);           // 重新插回 Active 頭部。
    //             }
    //             else {                          // 若該頁 R=0：近期未使用過，降級到 Inactive → 等待回收。
    //                 removeFromList(activeList_anon, activeMap_anon, base_it->page_id);      // 從 Active 尾端移除。【有 R-bit 才決定如何移動的新版本】
    //                 addToList(inactiveList_anon, inactiveMap_anon, base_it->page_id);       // 降級到 Inactive 頭部。
    //             }
    //             // int pageId = activeList_anon.back().page_id;                  // 同上方 else 功能：從 Active List 尾端取出該 page 的 page_id。【base_it->page_id 的寫法的舊版本】
    //             // removeFromList(activeList_anon, activeMap_anon, pageId);      // 從 Active List 中刪掉這個 pageId。
    //             // addToList(inactiveList_anon, inactiveMap_anon, pageId);       // 再降級加到 Inactive List 頭部。
    //         }
            
    //         while (inactiveList_anon.size() > cache_size / 4 ) {
    //             auto base_it = std::prev(inactiveList_anon.end());    // 查看佇列最後一個 page 是否使用過，即取 Inactive List 尾端（最久未處理）作為替換候選。
    //             if(base_it->reference){         // 若該頁 R=1：近期有使用過，升級到 Active。
    //                 removeFromList(inactiveList_anon, inactiveMap_anon, base_it->page_id);      // 先從 Inactive 尾端移除。
    //                 addToList(activeList_anon, activeMap_anon, base_it->page_id);               // 升回 Active 頭（給機會）。
    //             }
    //             else {                          // 若該頁 R=0：近期未使用過，視為冷頁 → 直接回收。
    //                 removeFromList(inactiveList_anon, inactiveMap_anon, base_it->page_id);      // 從 Inactive 尾端移除。
    //                 addToList(recentlyRemoved_anon, removedMap_anon, base_it->page_id);         // 加到 ghost 頭部，代表「最近被移除的頁面」，只做歷史紀錄，不再佔用實體 cache。
    //             }
    //             // int pageId = inactiveList_anon.back().page_id;                 // 同上方 else 功能：從 Inactive List 尾端取出該 page 的 page_id。【base_it->page_id 的寫法的舊版本】
    //             // removeFromList(inactiveList_anon, inactiveMap_anon, pageId);   // 從 Inactive List 尾端移除。
    //             // addToList(recentlyRemoved_anon, removedMap_anon, pageId);      // 加到 ghost 頭部，代表「最近被移除的頁面」，只做歷史紀錄，不再佔用實體 cache。
    //         }

    //         while (recentlyRemoved_anon.size() > cache_size / 4) {
    //             auto base_it = std::prev(recentlyRemoved_anon.end());  // 查看佇列最後一個 page 是否使用過，即取 Ghost List 尾端（最久未處理）作為替換候選。
    //             // int pageId = recentlyRemoved_anon.back().page_id;   // 同下方功能：從 recentlyRemoved 尾端取出該 page 的 page_id。【base_it->page_id 的寫法的舊版本】
    //             removeFromList(recentlyRemoved_anon, removedMap_anon, base_it->page_id);        // 完全從 ghost list / map 中移除，不再保留這個歷史。
    //         }
    //     } else {                // 檔案頁流程。
    //         while (activeList_file.size() > cache_size / 4) {
    //             auto base_it = std::prev(activeList_file.end()) ;
    //             if( base_it->reference ){
    //                 removeFromList(activeList_file, activeMap_file, base_it->page_id);
    //                 addToList(activeList_file, activeMap_file, base_it->page_id); 
    //             }
    //             else {
    //                 removeFromList(activeList_file, activeMap_file, base_it->page_id) ;
    //                 addToList(inactiveList_file, inactiveMap_file, base_it->page_id); 
    //             }
    //             // int pageId = activeList_file.back().page_id;
    //             // removeFromList(activeList_file, activeMap_file, pageId);
    //             // addToList(inactiveList_file, inactiveMap_file, pageId);
    //         }

    //         while (inactiveList_file.size() > cache_size / 4 ) {
    //             auto base_it = std::prev(inactiveList_file.end()) ;
    //             if( base_it->reference ){
    //                 removeFromList(inactiveList_file, inactiveMap_file, base_it->page_id);
    //                 addToList(activeList_file, activeMap_file, base_it->page_id); 
    //             }
    //             else {
    //                 removeFromList(inactiveList_file, inactiveMap_file, base_it->page_id) ;
    //                 addToList(recentlyRemoved_file, removedMap_file, base_it->page_id); 
    //             }
    //             // int pageId = inactiveList_file.back().page_id;
    //             // removeFromList(inactiveList_file, inactiveMap_file, pageId);
    //             // addToList(recentlyRemoved_file, removedMap_file, pageId);
    //         }

    //         while (recentlyRemoved_file.size() > cache_size / 4) {
    //             auto base_it = std::prev(recentlyRemoved_file.end()) ;
    //             // int pageId = recentlyRemoved_file.back().page_id;
    //             removeFromList(recentlyRemoved_file, removedMap_file, base_it->page_id);
    //         }
    //     }
    // }
   
    // 目前 anon 類型佔用的頁面總數（active + inactive）。
    int anon_size(){
      return activeList_anon.size() + inactiveList_anon.size() ;
    }
    
    // 目前 file 類型佔用的頁面總數（active + inactive）。
    int file_backed_size(){
      return activeList_file.size() + inactiveList_file.size() ;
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
    cache_size = atoi(argv[2]);             // 將字串轉為整數，作為單一類別佇列容量上限。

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
        
        // 判斷該頁面類型，只接受 "anonymous" 或 "file-backed"；strcmp 用於比較兩個字串，相等則回傳 0。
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
            int evict = manager.anon_size() - cache_size*0.8;          // 超標的頁數。
            manager.shrink(anon,evict);                                // 淘汰回到 80%。
            printf("anon %d\n" , manager.anon_size());                 // 印出匿名頁大小。
          }
        }

        // 檔案頁：每隔 2GB（524,288 筆）的資料量執行一次淘汰機制（背景回收）。
        if (file_cnt == 524288) {
          file_cnt = 0;   // 重置檔案頁背景回收的計數器。
          // 若使用量超過 80% 上限。
          if(manager.file_backed_size() >= cache_size*0.8) {
            int evict = manager.file_backed_size() - cache_size*0.8;          // 超標的頁數。
            manager.shrink(file_backed,evict);                                // 淘汰回到 80%。
            printf("file %d\n" , manager.file_backed_size());                 // 印出檔案頁大小。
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
