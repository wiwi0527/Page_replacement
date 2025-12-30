#include <bits/stdc++.h>              // 引入幾乎所有常用 STL 標頭（GCC 提供的偷懶寫法，包含 <vector>、<unordered_map>、<algorithm>、<cstdio> 等）。
#define HASHSIZE 1000000              // 拿來加快執行速度，目前這支程式實際上沒有用到。
using namespace std;                  // 可以直接寫 vector、unordered_map，不用每次都寫 std::。

// page 類型列舉：匿名頁（anonymous）= 0 & 檔案支援頁（file-backed）= 1。
enum PageType {
    anon,
    file_backed
};

// 全域 hash_table：該 map 記錄某個 PFN（page frame number）是否目前存在於 ARC 系統中（包含 T1/T2/B1/B2），用以加速查找。
unordered_map<unsigned int, bool> hash_table;  // key：unsigned int（PFN）；value：bool（true = 出現過 / 還在某個 list 裡）。

// 匿名 & 檔案頁各有 4 條 queue：mru = T1（只被使用一次的 page）、mfu = T2（被多次使用的常用 page）、 mrug = B1（T1 的 ghost：只記錄 pageId，不佔 cache 容量）、mfug = B2（T2 的 ghost）。
// 搭配各自的 map_* 來 O(1) 判斷 page 是否在某個 queue 裡。
vector<unsigned int> mru_anon, mfu_anon, mrug_anon, mfug_anon;
unordered_map<unsigned int, bool> map_mru_anon, map_mfu_anon, map_mrug_anon, map_mfug_anon;
vector<unsigned int> mru_file, mfu_file, mrug_file, mfug_file;
unordered_map<unsigned int, bool> map_mru_file, map_mfu_file, map_mrug_file, map_mfug_file;

float p_anon = 0.0, p_file = 0.0;  // ARC 的自適應參數 p，控制 T1 與 T2 的目標大小比例，T1 大約佔 p，T2 佔 c-p。
unsigned int c_anon, c_file;       // 匿名頁與檔案頁實際允許的「cache 容量上限」（通常是 cacheSize * 0.8）。
unsigned int cacheSize;            // 從命令列參數 argv[2] 取得，代表 basic cache 大小（例如 262144）。

unsigned int HitCount = 0, MissCount = 0;  // 全域命中次數 & 未命中次數。
int Anon_hitCnt, Anon_missCnt ;            // 匿名頁命中次數 & 未命中次數。
int File_hitCnt, File_missCnt ;            // 檔案頁命中次數 & 未命中次數。

// check：檢查某個 unordered_map 中是否存在 key x。
bool check(unordered_map<unsigned int, bool> &m, unsigned int x) {
    return m.count(x);  // 若存在回傳 1（true），否則 0（false）。
}

// queue_insert：將 page i 插入到 queue v 的「尾端」（視為最新）；同時維護對應的 map m，若 queue 已滿則先移除最舊的元素（v[0]）。
void queue_insert(vector<unsigned int> &v, unordered_map<unsigned int, bool> &m, unsigned int i) {
    // 若 queue v 已達 cacheSize 長度，代表這個 queue 不允許再更大 → 先刪掉最舊元素 v[0]。
    if (v.size() == cacheSize) {
        m.erase(v[0]);          // 從 map 中移除最舊元素的紀錄。
        v.erase(v.begin());     // 從 vector 頭部移除這個元素（index 0）。
    }
    v.push_back(i);             // 將新 page i 推到尾端，代表是最新使用。
    m[i] = true;                // 在 map 裡標記 i 存在於這個 queue 中。
}

// queue_delete：刪除 queue v 的「最舊元素」（v[0]），並同步更新 map m。
void queue_delete(vector<unsigned int> &v, unordered_map<unsigned int, bool> &m) {
    // 只有在 queue 非空時才刪除。
    if (!v.empty()) {
        m.erase(v[0]);          // 從 map 移除最舊元素。
        v.erase(v.begin());     // 從 vector 頭部移除 v[0]。
    }
}

// movefrom：將 page x 從 queue "from" 搬移到 queue "to"；同時更新 from/to 各自的 map，並處理 to queue 空間不足時的淘汰。
void movefrom(vector<unsigned int> &from, unordered_map<unsigned int, bool> &map_from,
              vector<unsigned int> &to, unordered_map<unsigned int, bool> &map_to, int x) {
    auto it = find(from.begin(), from.end(), x);  // 在 from queue 中找出 page x 的位置；auto 用以自動推斷變數類型。
    if (it != from.end()) from.erase(it);         // 如果有找到（不等於 end），則從 from 中移除該元素。
    map_from.erase(x);                            // 從 from 的 map 中移除對 x 的紀錄。

    // 檢查目的 queue to 是否已達 cacheSize 上限。
    if (to.size() == cacheSize) {
        map_to.erase(to[0]);                      // 若已滿，先從 map_to 移除最舊元素 to[0]。
        to.erase(to.begin());                     // 再從 to queue 開頭移除這個最舊元素。
    }
    to.push_back(x);                              // 將 x 推入目的 queue 的尾端（最新）。
    map_to[x] = true;                             // 在目的 map 裡標記 x 存在。
}

// Replace（ARC 核心）：依據 p 以及「目前 queue 狀況」決定要從 T1(mru) 或 T2(mfu) 淘汰誰，並移到對應 ghost list（B1 或 B2）。
void Replace(unsigned int i, float &p, PageType type) {
    // 根據頁面類型（anon/file），綁定匿名或檔案版本的 queue。
    vector<unsigned int> &mru = (type == anon) ? mru_anon : mru_file;     // T1。
    vector<unsigned int> &mfu = (type == anon) ? mfu_anon : mfu_file;     // T2。
    vector<unsigned int> &mrug = (type == anon) ? mrug_anon : mrug_file;  // B1。
    vector<unsigned int> &mfug = (type == anon) ? mfug_anon : mfug_file;  // B2。

    // 根據頁面類型（anon/file），綁定 queue 對應的 map。
    auto &map_mru = (type == anon) ? map_mru_anon : map_mru_file;
    auto &map_mfu = (type == anon) ? map_mfu_anon : map_mfu_file;
    auto &map_mrug = (type == anon) ? map_mrug_anon : map_mrug_file;
    auto &map_mfug = (type == anon) ? map_mfug_anon : map_mfug_file;

    // T1 至少有一頁才能淘汰，且 T1 比 p 還大 → T1 過胖 → 優先淘汰 T1，又或者是 i 在 B2 就算 T1 = p，也要淘汰 T1，避免 ARC 應「推大 T2」但 Replace 卻又「縮小 T2」。
    if ((mru.size() >= 1) && ((mru.size() > p) || (check(map_mfug, i) && (p == mru.size())))) {
        if (!mru.empty()) movefrom(mru, map_mru, mrug, map_mrug, mru[0]);  // 若 mru 非空，把 T1 最舊頁 mru[0] 丟到 B1(mrug)。
    }
    else {  // 否則，淘汰 T2。
        if (!mfu.empty()) movefrom(mfu, map_mfu, mfug, map_mfug, mfu[0]);  // 若 mfu 非空，把 T2 最舊頁 mfu[0] 丟到 B2(mfug)。
    }
}

// arc_lookup：對單一頁面 i（PFN）進行 ARC 查詢與更新；type 表示 anon / file。
void arc_lookup(unsigned int i, PageType type) {
    // 根據頁面類型（anon/file），綁定匿名或檔案版本的 queue。
    vector<unsigned int> &mru = (type == anon) ? mru_anon : mru_file;
    vector<unsigned int> &mfu = (type == anon) ? mfu_anon : mfu_file;
    vector<unsigned int> &mrug = (type == anon) ? mrug_anon : mrug_file;
    vector<unsigned int> &mfug = (type == anon) ? mfug_anon : mfug_file;

    // 根據頁面類型（anon/file），綁定 queue 對應的 map。
    auto &map_mru = (type == anon) ? map_mru_anon : map_mru_file;
    auto &map_mfu = (type == anon) ? map_mfu_anon : map_mfu_file;
    auto &map_mrug = (type == anon) ? map_mrug_anon : map_mrug_file;
    auto &map_mfug = (type == anon) ? map_mfug_anon : map_mfug_file;

    float &p = (type == anon) ? p_anon : p_file;           // p：ARC 自適應參數。
    unsigned int &c = (type == anon) ? c_anon : c_file;    // c：可使用的 cache 目標容量（例如 cacheSize * 0.8）。

    // 若 hash_table[i] 為 true，代表這個 PFN 曾經被看過，目前可能存在於 T1/T2/B1/B2 之中。
    if (hash_table[i]) {
        if (check(map_mru, i)) {          // 1) Hit in T1（mru）。
            if(type == anon) 
              Anon_hitCnt++;     // 匿名頁命中次數 +1。
            else
              File_hitCnt++;     // 檔案頁命中次數 +1。
            HitCount++;          // 全域命中次數 +1。
            movefrom(mru, map_mru, mfu, map_mfu, i);  // 根據 ARC：Hit in T1 → 升級到 T2。
        } else if (check(map_mfu, i)) {   // 2) Hit in T2（mfu）。
            if(type == anon) 
              Anon_hitCnt++;
            else
              File_hitCnt++;
            HitCount++;
            movefrom(mfu, map_mfu, mfu, map_mfu, i);  // Hit in T2 → 視為頻繁使用，更新它在 T2 中的位置（移到尾端），相當於把它從舊位置刪除再 push_back 一次。
        } else if (check(map_mrug, i)) {  // 3) Hit in B1（mrug，T1 的 ghost）→ Ghost Hit，實際上是 Miss。
            if(type == anon) 
              Anon_missCnt++;     // 匿名頁未命中次數 +1。
            else
              File_missCnt++;     // 檔案頁未命中次數 +1。
            MissCount++;          // 全域未命中次數 +1。

            // 根據 ARC：B1 命中 → 最近性重要 → 增加 p；而 p = min( c, p + max( |B2| / |B1|, 1 ) )。
            p = min((float)c, p + max((map_mfug.size() * 1.0f) / map_mrug.size(), 1.0f));
            // 進行替換：可能從 T1 或 T2 淘汰一頁到 B1/B2。
            Replace(i, p, type);
            movefrom(mrug, map_mrug, mfu, map_mfu, i);  // Hit in B1 → 從 B1(mrug) 搬回 T2(mfu)，視為熱門頁。
        } else if (check(map_mfug, i)) {  // 4) Hit in B2（mfug，T2 的 ghost）→ Ghost Hit，實際上也是 Miss。
            if(type == anon) 
              Anon_missCnt++;
            else
              File_missCnt++;
            MissCount++;

            // 根據 ARC：B2 命中 → 頻率重要 → 減少 p；而 p = max( 0, p - max( |B1| / |B2|, 1 ) )。
            p = max(0.0f, p - max((map_mrug.size() * 1.0f) / map_mfug.size(), 1.0f));
            // 進行替換：可能從 T1 或 T2 淘汰一頁到 B1/B2，以騰出空間給新的熱門頁 i。
            Replace(i, p, type);
            movefrom(mfug, map_mfug, mfu, map_mfu, i);  // Hit in B2 → 從 B2(mfug) 搬回 T2(mfu)，視為熱門頁。
        } else {                          // 5) hash_table[i] = true，但不在 T1/T2/B1/B2：視為 Miss。
            if(type == anon) 
              Anon_missCnt++;
            else
              File_missCnt++;
            MissCount++;
            
            int evict = cacheSize*0.1 - 1;   // evict：預計一次要額外多淘汰的頁數，用來做 10% 大量清除的構想（實際 while 已註解）。

            // 若 T1 + B1 已達目標容量 c。
            if ((mru.size() + mrug.size()) == c) {
                if (mru.size() < c) {  // 1) T1 還沒滿，但 B1 太大 → 優先從 B1 刪掉最舊 ghost。
                    hash_table[mrug[0]] = false;       // 從全域 hash 中註銷掉 B1 的最舊 ghost（mrug[0]）。
                    queue_delete(mrug, map_mrug);      // 並從 B1 queue / map 中刪除。
                    Replace(i, p, type);               // 然後進行一次 Replace：從 T1/T2 移頁面到 B1/B2。

                    // // 下方兩組 while 是打算一次多清除一些 T1/T2 中的頁面。
                    // while(evict != 0 && mru.size() != 0) {
                    //   hash_table[mru[0]] = false;  // 將 T1 最舊頁從 hash_table 中註銷。
                    //   queue_delete(mru, map_mru);  // 從 T1 刪除最舊頁。
                    //   Replace(i, p, type);         // 再次執行 Replace，繼續收縮 T1/T2 結構。
                    //   evict--;                     // 每次迴圈減少要清除的數量。
                    // }
                    
                    // while(evict != 0 && mfu.size() != 0) {
                    //   hash_table[mfu[0]] = false;  // 將 T2 最舊頁從 hash_table 中註銷。
                    //   queue_delete(mfu, map_mfu);  // 從 T2 刪除最舊頁。
                    //   Replace(i, p, type);         // 再次執行 Replace，繼續收縮 T1/T2 結構。
                    //   evict--;                     // 每次迴圈減少要清除的數量。
                    // }

                } else {               // 2) T1 滿，B1 幾乎為 0 → 直接從 T1 刪掉最舊元素。
                    hash_table[mru[0]] = false;       // 從全域 hash 中註銷掉 T1 的最舊頁（mru[0]）。
                    queue_delete(mru, map_mru);       // 並從 T1 刪除最舊頁。

                    // while(evict != 0 && mru.size() != 0) {
                    //   hash_table[mru[0]] = false;
                    //   queue_delete(mru, map_mru);
                    //   Replace(i, p, type);
                    //   evict--;
                    // } //

                    // while(evict != 0 && mfu.size() != 0) {
                    //   hash_table[mfu[0]] = false;
                    //   queue_delete(mfu, map_mfu);
                    //   Replace(i, p, type);
                    //   evict--;
                    // } //

                }
            }
            // 若 T1+T2+B1+B2 的總長度 >= c，代表整個 ARC 結構中記錄的頁面數量已達上限，需要處理 ghost。
            else if ((mru.size() + mfu.size() + mrug.size() + mfug.size()) >= c) {
                // 若 T1+T2+B1+B2 恰好 == 2*c，表示 ghost list 也滿 → 需要先清除 B2。
                if ((mru.size() + mfu.size() + mrug.size() + mfug.size()) == 2 * c) {
                    hash_table[mfug[0]] = false;       // 從全域 hash 中註銷掉 B2 的最舊 ghost（mfug[0]）。
                    queue_delete(mfug, map_mfug);      // 並從 B2 queue / map 中刪除。

                    // while(evict != 0 && mru.size() != 0) {
                    //   hash_table[mru[0]] = false;
                    //   queue_delete(mru, map_mru);
                    //   Replace(i, p, type);
                    //   evict--;
                    // }
                
                    // while(evict != 0 && mfu.size() != 0) {
                    //   hash_table[mfu[0]] = false;  
                    //   queue_delete(mfu, map_mfu);
                    //   Replace(i, p, type);
                    //   evict--;
                    // }

                }
                Replace(i, p, type);        // 不論是否 == 2c，只要 >= c 就一定執行一次 Replace。
            }
            queue_insert(mru, map_mru, i);  // 最後將 page i 插入 T1(mru) queue 的尾端，代表新加入的 page 在 recency 區。
            hash_table[i] = true;           // 並在 hash_table 中標記 i 存在。
        }
    }
    // 若 hash_table[i] 為 false：完全新頁（首次出現）必為 Miss。
    else {
        if(type == anon) 
          Anon_missCnt++;
        else
          File_missCnt++;
        MissCount++;

        int evict = cacheSize*0.1 - 1;   // evict：預計一次要額外多淘汰的頁數，用來做 10% 大量清除的構想（實際 while 已註解）。
        
        // 若 T1 + B1 已達目標容量 c。
        if ((mru.size() + mrug.size()) == c) {
            if (mru.size() < c) {  // 1) T1 還沒滿，但 B1 太大 → 優先從 B1 刪掉最舊 ghost。
                hash_table[mrug[0]] = false;       // 從全域 hash 中註銷掉 B1 的最舊 ghost（mrug[0]）。
                queue_delete(mrug, map_mrug);      // 並從 B1 queue / map 中刪除。
                Replace(i, p, type);               // 然後進行一次 Replace：從 T1/T2 移頁面到 B1/B2。

                // // 下方兩組 while 是打算一次多清除一些 T1/T2 中的頁面。
                // while(evict != 0 && mru.size() != 0) {
                //   hash_table[mru[0]] = false;
                //   queue_delete(mru, map_mru);
                //   Replace(i, p, type);
                //   evict--;
                // }

                // while(evict != 0 && mfu.size() != 0) {
                //    hash_table[mfu[0]] = false;
                //    queue_delete(mfu, map_mfu);
                //    Replace(i, p, type);
                //    evict--;
                // }

            } else {               // 2) T1 滿，B1 幾乎為 0 → 直接從 T1 刪掉最舊元素。
                hash_table[mru[0]] = false;       // 從全域 hash 中註銷掉 T1 的最舊頁（mru[0]）。
                queue_delete(mru, map_mru);       // 並從 T1 刪除最舊頁。

                // while(evict != 0 && mru.size() != 0) {
                //   hash_table[mru[0]] = false;  
                //   queue_delete(mru, map_mru);
                //   Replace(i, p, type);
                //   evict--;
                // }

                // while(evict != 0 && mfu.size() != 0) {
                //    hash_table[mfu[0]] = false;
                //    queue_delete(mfu, map_mfu);
                //    Replace(i, p, type);
                //    evict--;
                // }

            }
        }
        // 若 T1+T2+B1+B2 的總長度 >= c，代表整個 ARC 結構中記錄的頁面數量已達上限，需要處理 ghost。
        else if ((mru.size() + mfu.size() + mrug.size() + mfug.size()) >= c) {
            // 若 T1+T2+B1+B2 恰好 == 2*c，表示 ghost list 也滿 → 需要先清除 B2。
            if ((mru.size() + mfu.size() + mrug.size() + mfug.size()) == 2 * c) {
                hash_table[mfug[0]] = false;       // 從全域 hash 中註銷掉 B2 的最舊 ghost（mfug[0]）。
                queue_delete(mfug, map_mfug);      // 並從 B2 queue / map 中刪除。

                // while(evict != 0 && mru.size() != 0) {
                //   hash_table[mru[0]] = false;
                //   queue_delete(mru, map_mru);
                //   Replace(i, p, type);
                //   evict--;
                // }   

                // while(evict != 0 && mfu.size() != 0) {
                //     hash_table[mfu[0]] = false;  
                //     queue_delete(mfu, map_mfu);
                //     Replace(i, p, type);
                //     evict--;
                // }

            }
            Replace(i, p, type);        // 不論是否 == 2c，只要 >= c 就一定執行一次 Replace。
        }
        queue_insert(mru, map_mru, i);  // 最後將 page i 插入 T1(mru) queue 的尾端，代表新加入的 page 在 recency 區。
        hash_table[i] = true;           // 並在 hash_table 中標記 i 存在。
    }
}

// shrink：設計用來「額外壓縮 ARC 結構」的函式（目前 main 的呼叫都被註解掉，所以實際運行時幾乎不會用到這個函式）。
void shrink(unsigned int i, PageType type, int &evict ) {
    // 根據頁面類型（anon/file），綁定匿名或檔案版本的 queue。
    vector<unsigned int> &mru = (type == anon) ? mru_anon : mru_file;
    vector<unsigned int> &mfu = (type == anon) ? mfu_anon : mfu_file;
    vector<unsigned int> &mrug = (type == anon) ? mrug_anon : mrug_file;
    vector<unsigned int> &mfug = (type == anon) ? mfug_anon : mfug_file;

    // 根據頁面類型（anon/file），綁定 queue 對應的 map。
    auto &map_mru = (type == anon) ? map_mru_anon : map_mru_file;
    auto &map_mfu = (type == anon) ? map_mfu_anon : map_mfu_file;
    auto &map_mrug = (type == anon) ? map_mrug_anon : map_mrug_file;
    auto &map_mfug = (type == anon) ? map_mfug_anon : map_mfug_file;

    float &p = (type == anon) ? p_anon : p_file;           // p：ARC 自適應參數。
    unsigned int &c = (type == anon) ? c_anon : c_file;    // c：可使用的 cache 目標容量。
    
    // int evict = cacheSize*0.1 - 1 ;   // evict：預計一次要額外多淘汰的頁數，用來做 10% 大量清除的構想（原本在 shrink 自己內部重新宣告 evict，被註解掉，現在改由參數傳入）。
    
    // 若 T1 + B1 == c：表示「實際+ghost」已佔滿可用空間。
    if ((mru.size() + mrug.size()) == c) {
        // T1 未滿 → B1 有冗餘，本來應該清 B1 / T1 / T2，一段都被註解掉。
        if (mru.size() < c) {
            // hash_table[mrug[0]] = false;
            // queue_delete(mrug, map_mrug);
            // Replace(i, p, type);     
            
            // while(evict != 0 && mru.size() != 0) {
            //   hash_table[mru[0]] = false;
            //   queue_delete(mru, map_mru);
            //   Replace(i, p, type);
            //   evict--;
            // }     
            
            // while(evict != 0 && mfu.size() != 0) {
            //    hash_table[mfu[0]] = false;
            //    queue_delete(mfu, map_mfu);
            //    Replace(i, p, type);
            //    evict--;
            //  }
                  
        } 
        // T1 已滿 → 直接清除 T1 最舊頁。
        else {
            hash_table[mru[0]] = false;
            queue_delete(mru, map_mru ) ;     
            
            // while(evict != 0 && mru.size() != 0) {
            //   hash_table[mru[0]] = false;
            //   queue_delete(mru, map_mru);
            //   Replace(i, p, type);
            //   evict--;
            // }     
            
            // while(evict != 0 && mfu.size() != 0) {
            //    hash_table[mfu[0]] = false;
            //    queue_delete(mfu, map_mfu);
            //    Replace(i, p, type);
            //    evict--;
            //  }       
        }
    } 
    // 若 T1+T2+B1+B2 >= c，代表 ARC 總結構已到上限。
    else if ((mru.size() + mfu.size() + mrug.size() + mfug.size()) >= c) {
        // 若總長度 == 2c，表示 ghost list 也佔滿，需要先清 B2。
        if ((mru.size() + mfu.size() + mrug.size() + mfug.size()) == 2 * c) {
            hash_table[mfug[0]] = false;
            queue_delete(mfug, map_mfug);
        
            // while(evict != 0 && mru.size() != 0) {
            //   hash_table[mru[0]] = false;
            //   queue_delete(mru, map_mru);
            //   Replace(i, p, type);
            //   evict--;
            // }     
            
            // while(evict != 0 && mfu.size() != 0) {
            //    hash_table[mfu[0]] = false;
            //    queue_delete(mfu, map_mfu);
            //    Replace(i, p, type);
            //    evict--;
            //  }
        }
        Replace(i, p, type);    // 不論是否 == 2c，只要 >= c，就呼叫 Replace 進一步調整 T1/T2。
    }
}

// main：讀 trace，依據 PFN 與 folio_type (anonymous/file-backed) 呼叫 arc_lookup 模擬 ARC。
int main(int argc, char *argv[])
{
    HitCount = 0;                    // 初始化總命中次數。
    MissCount = 0;                   // 初始化總未命中次數。

    // 檢查參數，需要 argc = 2 個項目（argv[0] = 程式名，argv[1] = 追蹤檔路徑）。
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <log_file_name>\n", argv[0]);   // 印出使用說明：程式名 + log 檔名。
        return -1;                                                 // 參數不足 → 結束程式。
    }

    // 以 C 介面開檔；argv[1] 為輸入的追蹤檔名，唯讀模式。
    FILE *log_file = fopen(argv[1], "r");
    // 檢查檔案是否成功開啟。
    if (log_file == NULL) {
        perror("Error opening file");                              // 若失敗，用 perror 輸出系統錯誤原因。
        return -1;                                                 // 以非 0 代碼結束（表示錯誤）。
    }

    char phy_addr_str[256];           // 暫存測資中 physical address（十六進位字串）的 buffer。
    char folio_type_str[256];         // 暫存測資中 page type 字串的 buffer。
    unsigned long long phy_addr = 0;  // 整數化後的實體位址。

    int cnt = 0, total = 0, anon_cnt = 0, file_cnt = 0;  // 目前讀到的有效存取數量、目前處理的總行數、匿名/檔案頁存取次數的統計，用於定期 shrink（原本設計）。
    // cacheSize = 262144;                               // cacheSize 預設註解掉的版本：固定 262144。
    cacheSize= atoi(argv[2]) ;                           // 這裡實際上使用 argv[2] 的值當做 cacheSize（以十進位字串轉整數）。
    p_anon = p_file = 0.0;                               // 初始 p 都為 0（p 一開始偏向全部給 T2 → Not exactly，但先從 0 開始慢慢自適應）。
    c_anon = c_file = cacheSize *0.8;                    // 對匿名 / 檔案頁，各自給定容量上限 c_anon / c_file，取 cacheSize 的 0.8 倍。

    // 逐行一次讀入兩欄「位址（16 進位）」+「頁面類型（字串）」。
    while (fscanf(log_file, "%s %s", phy_addr_str, folio_type_str) != EOF) {
        sscanf(phy_addr_str, "%llx", &phy_addr);      // 將讀取的 16 進制字符串轉換為 64 位整數（實體位址）。
        unsigned int phy_frame_num = phy_addr >> 12;  // 右移 12 取得 PFN（4KB page 假設）。
        
        cnt++;    // 目前讀到的有效存取數量 +1。
        total++;  // 目前處理的總行數 +1。
        
        // 判斷頁面類型，只接受 "anonymous" 或 "file-backed"；strcmp 用於比較兩個字串，相等則回傳 0。
        if (strcmp(folio_type_str, "anonymous") == 0 || strcmp(folio_type_str, "file-backed") == 0) {
            if (strcmp(folio_type_str, "anonymous") == 0) { // 若為匿名頁。
                anon_cnt++;                                 // 匿名頁存取次數 +1。
                arc_lookup(phy_frame_num, anon);
            } else {                                        // 若為檔案頁。
                file_cnt++;                                 // 檔案頁存取次數 +1。
                arc_lookup(phy_frame_num, file_backed);
            }
        } else { // 有些測資有問題，跳過該測資。
            cnt--;    // 目前讀到的有效存取數量 -1。
            total--;  // 目前處理的總行數 -1。
            continue;
        }

        // // 下方兩大 if 本來打算「每 524288 筆匿名/檔案存取，就定期呼叫 shrink」的機制。
        // if (anon_cnt == 524288) {
        //   anon_cnt = 0;
        //   if(( mru_anon.size() + mfu_anon.size()) >= cacheSize*0.8) {
        //     int evict = (mru_anon.size() + mfu_anon.size()) - cacheSize*0.8 ;
        //     shrink(0,anon,evict) ;
        //     printf("anon %ld\n" , (mru_anon.size() + mfu_anon.size())) ;
        //   }
        // }

        // if (file_cnt == 524288) {
        //   file_cnt = 0;
        //   if( (mru_file.size() + mfu_file.size()) >= cacheSize*0.8) {
        //     int evict = (mru_file.size() + mfu_file.size()) - cacheSize*0.8 ;
        //     shrink(0,file_backed,evict) ;
        //     printf("file %ld\n" , (mru_file.size() + mfu_file.size())) ;
        //   }
        // }
    }

    // 讀檔結束，關閉 log_file。
    fclose(log_file);
    
    // 印出命中數與未命中數。
    std::cout << "\nHitCnt: " << HitCount << "\nMissCnt: " << MissCount;
    std::cout << "\nFILE_HitCnt: " << File_hitCnt << "\nFILE_MissCnt: " << File_missCnt;
    std::cout << "\nANON_HitCnt: " << Anon_hitCnt << "\nANON_MissCnt: " << Anon_missCnt;
    
    // 計算命中率。
    printf("\nHit Ratio = %5.4f %%\n", ((float)(HitCount * 100) / (HitCount + MissCount)));
    printf("\nFILE Hit Ratio = %5.4f %%\n", ((float)(File_hitCnt * 100) / (File_hitCnt + File_missCnt)));
    printf("\nAnon Hit Ratio = %5.4f %%\n", ((float)(Anon_hitCnt * 100) / (Anon_hitCnt + Anon_missCnt)));
    return 0;
}
