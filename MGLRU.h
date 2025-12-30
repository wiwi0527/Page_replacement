#include <iostream>                   // 引入 C++ 標準程式庫的輸入/輸出串流（如 std::cout、std::endl）。
#include <algorithm>                  // 引入泛用演算法函式（如 std::min、std::max、std::log2），供容器操作時使用。 
#include <list>                       // 引入 std::list 容器（雙向鏈結串列）。
#include <vector>                     // 引入 std::vector 動態陣列容器。
#include <iterator>                   // 引入 std::iterator 與相關 iterator traits。
#include <map>                        // 引入 C++ std::map：用於「頁框號 → list 節點 iterator」做索引，以快速查找。
#include "assert.h"                   // 引入 assert() 斷言函式，可在除錯階段檢查條件。
#include <string.h>                   // 引入字串處理函式，如 strcmp、memcpy 等。
#include <cmath>                      // 引入數學函式，如 std::log2、std::floor 等。
#include <fstream>                    // 引入檔案 I/O 相關功能（本檔雖沒直接用，但保留以防日後擴充）。

// U = Unsigned（無號整數 literal），避免 signed/unsigned mismatch，使比較與運算更精準、安全，符合 kernel coding style。
#define MAX_NR_GENS 4U             // 最多可以有幾個 Generation（多代 LRU 的代數上限），用於輪替使用。
#define MIN_NR_GENS 2U             // 最少需保持幾個 Generation（避免代數太少，影響冷熱分層），用於輪替使用。
#define MAX_NR_TIERS 4U            // 最大 tier 數量（依 reference 次數將頁面分不同 tier）。

#define NR_HIST_GENS 4U            // 統計用：每個 Generation 維護一組歷史統計（refault / evict …）。
#define ANON_AND_FILE 2U           // 頁面類型數量 = anon + file-backed = 2。

#define LRU_REFS_WIDTH 2U                  // 代表 referenced 次數的位寬 = 2 bits。           
#define MAX_REFS (1 << LRU_REFS_WIDTH)     // 由 2 bits 可表示的最大 reference 計數：1<<2 = 4。referenced 參數 upper bound 4

// page 類型列舉：匿名頁（anonymous）& 檔案支援頁（file-backed）。
enum page_type {
  anon,
  file_backed
};

// 記憶體壓力水位列舉：對應 Linux 的 low / high / full 等 watermark。
enum water_mark{ 
  low,                       
  high,                       
  full
};

// 表示頁面命中且位於哪一條 list。
enum list_access {
  list_one_hit,
  list_two_hit,
  list_three_hit,
  list_four_hit,
  shadow_hit      // 即 evicted_list。
};

// ctrl_pos：PID 控制器用來記錄 refault / evict 統計用的結構。
struct ctrl_pos {
  unsigned long refaulted;  // 被 refault（即重新存取）的頁面數。
  unsigned long total;      // 被 evict + protected 的總頁面數。
  int gain;                 // 權重，用於調整 swappiness 比例計算。
};

typedef unsigned long long u64;  // 定義 64-bit 無號整數型別簡稱 u64。

// 全域變數：紀錄整體 page Hit / Miss 次數。
u64 HitCnt;
u64 MissCnt;

// 分別統計 anonymous / file-backed 的 Hit / Miss 次數。
u64 Anon_hitCnt, Anon_missCnt;
u64 File_hitCnt, File_missCnt;

// 模擬 Linux 中 folio / page 的資料結構。
struct page {
  u64 pfn;                 // page frame number（PFN, 物理頁框號）。
  u64 last_access_time;    // 上一次存取的 virtual time（邏輯時間戳）。
  u64 tier;                // page tier（依 reference 程度分層）。
  u64 fre;                 // page frequency（額外累計 reference 次數）。
  u64 seq;                 // page 應該處於的序列號（Generation sequence）。
  bool referenced;         // referenced bit（近期被存取過）。
  bool workingset;         // workingset bit（曾被認定為 working set）。
  int type;                // page 類型：anon 或 file_backed。

  // 簡易建構函式：只設定 pfn、時間與頻率 fre = 0。
  page(u64 addr, int time) : pfn(addr), last_access_time(time), fre(0) {}
  // 完整建構：初始化 pfn、時間、fre、seq、flag 與 type。
  page(u64 addr, int time, u64 f, u64 current_seq, int type) : pfn(addr), last_access_time(time), fre(f),
                                                               seq(current_seq), referenced(false), workingset(false),
                                                               type(type) {}
};

/* 
 將序列號取 mod（最大 Generation 數量），來獲得對應的 list index。

 假設現在 max_seq = 10, min_seq = 8 取餘數 4，
 則 mod(10) = 2, mod(8) = 0。

 *              +------------+ 
 *              |   gen  3   | 
 *              +------------+  
 *              +------------+ 
 *              |   gen  2   |  <--- max_seq 目前最老一代 list。
 *              +------------+  
 *              +------------+ 
 *              |   gen  1   | 
 *              +------------+             
 *              +------------+ 
 *              |   gen  0   |  <--- min_seq 目前最新一代 list。
 *              +------------+    
 
*/

// 將 seq（邏輯世代編號）映射到實際 lru_gen 陣列 index（0 ~ MAX_NR_GENS-1）；inline：用來建議編譯器將一個函式的內容直接嵌入到呼叫它的地方，目的是消除函式呼叫的額外開銷（overhead）。
static inline int lru_gen_from_seq(unsigned long seq) {
  return seq % MAX_NR_GENS;
}

// 依照 refs（reference 次數）計算 tier。
static inline int lru_tier_from_refs(int refs) {
  refs++;                                          // 先 +1，避免 log2(0) 之未定義問題。
  if (refs <= 1) return 0;                         // refs <= 1 時，歸類為 tier 0。
  return (int)(std::log2(refs - 1)) + 1;           // refs > 1 時，將 (refs-1) 取 log2，再 +1 得到 tier 級數。（目的：用「對數刻度」縮小 ref 次數的差異，讓頻繁被存取的頁面「成長速度變慢」，避免偏斜）
}

// 根據 max_seq 與 min_seq 計算該類型（anon / file-backed）的 Generation 數量，即有幾代 list。
static int get_nr_gens(u64 max_seq , u64 min_seq[], int type) {
	return max_seq - min_seq[type] + 1;
}

// MGLRU 主類別：模擬 Linux multi-generational LRU 的行為。
class MGLRU {
public:
    // 預設建構：沒設定 cache 大小。
    MGLRU() {}
    // 建構函式：給定 cache 大小。
    MGLRU(u64 size) : cache_max_size(size),
                      max_seq(1)              // 初始 max_seq = 1。
                    { min_seq[0] = 0;         // anon 最老 seq 初始化為 0。
                      min_seq[1] = 0;         // file-backed 最老 seq 初始化為 0。
                      // 針對兩種 page type 初始化控制器統計。
                      for (int type = 0; type < 2; type++)
                        reset_ctrl_pos(type, false);
                    }
    // 解構函式：目前未作特別釋放，仰賴 STL 自動清理。
    ~MGLRU() {}

    // add_new_page：將新的 page 加入到當前最新的一代 list。
    void add_new_page(u64 pfn, int time, int type) {
        page page(pfn, time, 0, max_seq, type);                    // 建立一個新的 page 物件，freq = 0，seq = max_seq。
        int gen = lru_gen_from_seq(max_seq);                       // 由 max_seq 計算出對應的 Generation index。
        lru_gen[gen][type].push_front(page);                       // 將 page 插入該 Generation 清單的頭部（代表較新）。
        map_lru_gen[gen][type][pfn] = lru_gen[gen][type].begin();  // 在 map 裡記錄 PFN 對應到 list iterator，用於 O(1) 定位。
    }

    // is_refault_page：判斷這一個頁面是否為 refault（重讀），並且將其加入最新的一代，並且更新 hist 統計數據。
    bool is_refault_page(u64 pfn, int time, int type) {
      auto temp = evicted_map[type][pfn];              // 從 evicted_map (shadow list) 中取出對應 iterator（前提：呼叫者已確認存在）。
      bool is_refault = (temp->seq == min_seq[type]);  // refault 定義：該頁被 evict 時所在的 seq 恰好是目前最老的 min_seq。
  
      evicted_list[type].erase(temp);                  // 從 evicted_list 中刪除此節點（shadow list 移除）。
      evicted_map[type].erase(pfn);                    // 從 evicted_map 中移除此 PFN 的 mapping。
  
      if (is_refault) {
          int hist = lru_gen_from_seq(min_seq[type]);                // hist index：根據 min_seq 映射到歷史統計維度。
          int refs = (temp->workingset ? 1 : 0) + temp->fre;         // 計算該 page 的 refs：workingset + fre。
          int tier = lru_tier_from_refs(refs);                       // 由 refs 計算 tier。
          refaulted_pages[hist][type][tier]++;                       // 在 refaulted_pages 直方圖中累加該 tier 的 refault 次數。
  
          page page(pfn, time, 0, max_seq, type);                    // 建立一個新的 page 物件，freq = 0，seq = max_seq。
          int gen = lru_gen_from_seq(max_seq);                       // 由 max_seq 計算出對應的 Generation index。
          lru_gen[gen][type].push_front(page);                       // 將 page 插入該 Generation 清單的頭部（代表較新）。
          map_lru_gen[gen][type][pfn] = lru_gen[gen][type].begin();  // 在 map 裡記錄 PFN 對應到 list iterator，用於 O(1) 定位。
          return true;
      } else {
          return false;  // 不是 refault，只是 hit 到舊的 shadow 訊息，回傳 false。
      }
    }
  
    // find_page：找尋 page 是否在 cache。
    bool find_page(u64 pfn, int &gen_idx, int &type_idx ) {
      // 第一階段：在所有 Generation + type 的 lru_gen 中尋找此 PFN。
      for (int i = 0 ; i < MAX_NR_GENS ; i++) {
        for (int j = 0 ; j < 2 ; j++) {
          // 檢查 map_lru_gen[i][j] 是否有此 PFN；find(pfn) 在容器中找到有效位置會有其回傳值，沒找到則會回傳結尾迭代器，即 end()。
          if (map_lru_gen[i][j].find(pfn) != map_lru_gen[i][j].end()) {
            gen_idx = i;   // 記錄 Generation index。
            type_idx = j;  // 紀錄 page 類型 index（anon / file）。
            return true;   // 找到了，回傳 true。
          }
        }    
      }
      
      // 第二階段：沒在 cache 裡，改看是否在 shadow list（evicted_map）。
      for (int k = 0 ; k < ANON_AND_FILE; k++) {
        // 若在 evicted_map 中找到 PFN，代表 shadow hit。
        if (evicted_map[k].find(pfn) != evicted_map[k].end()) {
          gen_idx = shadow_hit;  // 用特別的 enum 值表示 shadow hit。
          type_idx = k;          // 記錄對應的 page 類型。
          return true;
        }
      }

      // 若上述都沒找到，代表 cache miss，為完全新頁。
      gen_idx = -1;
      type_idx = -1;
      return false;
    }


    // set_page_flags：更新 page 的標誌。
    inline void set_page_flags(std::list<page>::iterator temp) {
      if (!temp->referenced)       // 先看 referenced 是否為 false，若沒設過就設定為 true。
        temp->referenced = true;
      else if (!temp->workingset)  // 若 referenced 已為 true，但 workingset 還沒設，則把 workingset 設為 true。
        temp->workingset = true;
      else                        // 若 referenced 與 workingset 都已為 true，代表已經是 working set，多加一次 fre。
        temp->fre++;

      // fre 上限為 3（與 MAX_REFS=4 搭配使用）。
      if (temp->fre >= 3) 
        temp->fre = 3; 
    }


    // clear_page_flags：初始化 page 的標誌（被 promote 時重置 flags）。
    inline void clear_page_flags(page &temp) {
        temp.referenced = false;    // 清除 referenced。
        temp.workingset = false;    // 清除 workingset。
        temp.fre = 0;               // 清除 frequency 累加。
        temp.tier = 0;              // tier 重設為 0。
    }

    // update_page_metadata：更新 access 到的 page 相關 metadata（時間、tier、seq 等）。
    void update_page_metadata(int time, u64 pfn, int gen_idx, int type_idx ) {
        auto temp = map_lru_gen[gen_idx][type_idx][pfn];    // 透過 map_lru_gen 找到 page 在 list 中的 iterator。
        set_page_flags(temp);                               // 根據目前 flags 狀態更新 referenced、workingset、fre。

        // 再次計算 refs = workingset + fre，用於決定 tier。
        int refs = (temp->workingset ? 1 : 0) + temp->fre;
        int tier = lru_tier_from_refs(refs);
    
        temp->last_access_time = time;  // 更新最後存取時間。
        temp->tier = tier;              // 更新 tier。
        temp->seq = max_seq;            // 更新 seq = max_seq（表示屬於最新世代的視角）。
    }

    /****************************************************************
     *                          PID 控制器                           *
     ****************************************************************/

     // read_ctrl_pos：讀取統計資訊，對指定 type、tier 計算 refaulted、total，並套上 gain。
     void read_ctrl_pos(int type, int tier, int gain, struct ctrl_pos *pos) {
      int hist = lru_gen_from_seq(min_seq[type]);  // 找出當前 min_seq 對應的 hist index。
  
      // refaulted = 過去平均 + 當前 hist 的 refault 數。
      pos->refaulted = avg_refaulted[type][tier] + refaulted_pages[hist][type][tier];
      // total = 過去平均 +（被 evicted + 被 protected）總數。
      pos->total = avg_total[type][tier] + evicted_pages[hist][type][tier];
  
      // 若 tier > 0，將被保護的頁面數也算入 total。
      if (tier)
        pos->total += protected_pages[hist][type][tier - 1];
  
      pos->gain = gain;  // 設定此組 ctrl_pos 的 gain 權重。
    }

    // reset_ctrl_pos：重設控制器統計（avg_refaulted / avg_total / hist counters）。
    void reset_ctrl_pos(int type, bool carryover) {
      int hist, tier;
      // clear 變數決定是否清除當前 hist 的統計資料；若 carryover = true，表示要進行歷史數據的折半搬移。
      bool clear = carryover ? NR_HIST_GENS == 1 : NR_HIST_GENS > 1;
      // seq 選擇 carryover 時以 min_seq[type] 為基礎，否則用 max_seq+1。
      u64 seq = carryover ? min_seq[type] : max_seq + 1;

      // printf("hi") ;
      // 若不是 carryover 且不需要 clear，則直接返回。
      if (!carryover && !clear)
        return;
  
      hist = lru_gen_from_seq(seq);  // hist index = seq 對應的 Generation index。
  
      // 逐 tier 更新、清除統計。
      for (tier = 0; tier < MAX_NR_TIERS; tier++) {
        if (carryover) {
            unsigned long sum;
  
            // avg_refaulted = avg_refaulted + 當前 hist 的 refaulted，再除 2。
            sum = avg_refaulted[type][tier] + refaulted_pages[hist][type][tier];
            avg_refaulted[type][tier] = sum / 2;
            // printf("avg_refaulted:%d\n", avg_refaulted[type][tier]);
  
            // avg_total = avg_total + protected + evicted，再除 2。
            sum = avg_total[type][tier] + protected_pages[hist][type][tier] + evicted_pages[hist][type][tier];
            avg_total[type][tier] = sum / 2;
            // printf("avg_total:%d\n", avg_total[type][tier]);
        }
  
        if (clear) {
          // 清空當前 hist 的 refault、evict、protected 統計。
          refaulted_pages[hist][type][tier] = 0;
          evicted_pages[hist][type][tier] = 0;
          protected_pages[hist][type][tier] = 0;
        }
      }
    }

    // positive_ctrl_err：判斷控制誤差是否為「正向」（用於 swappiness / type 選擇）；sp：現在掃描到的位置；pv：上次掃到的位置或基準點；其一條件為真就回傳 true。
    bool positive_ctrl_err(const struct ctrl_pos *sp, const struct ctrl_pos *pv) {
      return pv->refaulted < 64 || 
             (pv->refaulted * (sp->total + 64) * sp->gain <= (sp->refaulted + 1) * pv->total * pv->gain);
    }

    /***************************************************************
     *                          the Aging                          *
     ***************************************************************/

    // should_run_aging：判斷是否進行 Aging；can_swap = true 為處理 anon 可用 swap；若 false 為處理 file-backed 不能 swap，必須 file writeback。
    bool should_run_aging(bool can_swap) {
      int type, gen;
      u64 total = 0;   // 所有頁面數量。
      u64 young = 0;   // 最年輕一代的頁面數。
      u64 old = 0;     // 老化、可回收一代邊界附近的頁面數。

      // 若另一種類型 page 的最老世代往後數 MIN_NR_GENS 仍沒追上目前最新世代 max_seq，表示該類型 page 代數不足，沒有足夠老的頁可回收，直接回傳 true（建議 Aging）。
      if (min_seq[!can_swap] + MIN_NR_GENS > max_seq)
        return true;

      // 統計所有 type、seq 的頁面數，以及有多少 young、old Generation 的頁面。
      for (type = 0 ; type < 2 ; type++) {  // 兩種 page 類型：0 = anon, 1 = file_backed，逐一統計。
        u64 seq;                           // 宣告一個變數 seq，用來走訪該類型的所有世代序號。                  
    
        // 從該 type 的最老世代 min_seq[type] 一路走到最新世代 max_seq。
        for (seq = min_seq[type]; seq <= max_seq; seq++) {
          u64 size = 0;                           // 每次迴圈先把當前這個 seq 的頁面數 size 歸零。
          gen = lru_gen_from_seq(seq);            // 根據「邏輯上的 seq」換算到實際使用的 gen index（0 ~ MAX_NR_GENS-1）。

          size += lru_gen[gen][type].size();      // 取出這個 gen + type 對應的 list 長度（頁面數），累加到 size（其實這裡只有加一次）。
          total += size;                          // 所有世代的頁面數累計到 total（全系統 page 總數的一部分）。

          if(seq == max_seq)                      // 如果目前看的這個 seq 就是最新一代（max_seq）。
            young += size;                        // 把這一代的頁面數加到 young（代表「年輕頁」總量）。
          else if(seq + MIN_NR_GENS == max_seq)   // 否則，與最新一代相隔 MIN_NR_GENS 的那一代 = 最老可回收的一代；而 G0 在 MGLRU 裡並不保證是真正「最老」的世代，它只是序列中的一個位置（mod 出來的 index），不代表它的 seq 就是最老。
            old += size;                          // 把這一代的頁面數加到 old（代表「較老頁」總量）。
        }
      }
      
      // 若另一種類型 page 的最老世代往後數 MIN_NR_GENS 已經追上目前最新世代 max_seq，其總代數已經達到 4 代表世代數夠多，暫時不需要 Aging。
      if (min_seq[!can_swap] + MIN_NR_GENS < max_seq)
        return false;

      // 在「世代數卡在臨界值」時（剛好等於 MIN_NR_GENS），才需要看 young/old 比例。
      if (young * 2 > total) {    // 年輕頁面超過總頁面一半，需要進行老化。
        return true;
      }    
      else if (old * 4 < total) { // 老舊頁面數量小於總頁面 1/4，需要進行老化。
        return true;
      }

      return false;
    }

    // get_tier_idx：計算出最老 gen 的哪一個 tier 以上需要進行保護。
    int get_tier_idx(int type) {
      struct ctrl_pos sp, pv;
      read_ctrl_pos(type, 0, 1, &sp);  // sp：現在掃描到的位置，以 tier 0 為基準。
  
      int tier;
      for (tier = 1; tier < MAX_NR_TIERS; tier++) {
          read_ctrl_pos(type, tier, 2, &pv);  // pv：上次掃到的位置或基準點，高 tier 採用 gain = 2。
          // 若誤差不再為正向，停止。
          if (!positive_ctrl_err(&sp, &pv))
              break;
      }
  
      return tier - 1;  // 回傳最後一個仍被視為需要保護的 tier index。
    }

    // get_type_to_scan：計算出要優先掃描回收哪一個類別的 page，並計算出 gen 的哪一個 tier 以上需要進行保護；swappiness：權重，影響優先淘汰那一個類別 page。
    int get_type_to_scan(int *tier_idx , int swappiness) {
      struct ctrl_pos sp, pv;                          // sp：現在掃描到的位置；pv：上次掃到的位置或基準點。
      int gain[2] = {swappiness, 200 - swappiness};    // gain[0] = 針對 anon 的權重，gain[1] = 針對 file-backed 的權重。
      int type;
  
      // 先評估 anon 的 tier0 與 file-backed 的 tier0 誤差。
      read_ctrl_pos(anon, 0, gain[anon], &sp);
      read_ctrl_pos(file_backed, 0, gain[file_backed], &pv);

      // 若 positive_ctrl_err 為正向（true），代表 file-backed 還有空間，可以比較先掃 file。
      type = positive_ctrl_err(&sp, &pv) ? file_backed : anon;

      // 用「另一個 page type 的基準」與「本 page type 的高 tier」的誤差，來微調/校正掃描控制位置。
      read_ctrl_pos(!type, 0, gain[!type], &sp);       // 讀取「另一個 page type（!type）」在 tier = 0 的控制位置（ctrl_pos），用 gain[!type] 當權重，結果寫入 sp（scan position）。
      int tier;                                        // 宣告迴圈變數 tier，用來從較高 tier 逐層檢查（通常 tier 越高代表越熱/越被保護的頁）。
      for (tier = 1; tier < MAX_NR_TIERS; tier++) {    // 從 tier = 1 開始到最高 tier（MAX_NR_TIERS-1），逐層嘗試用更熱的 tier 來檢查是否需要調整 sp；從 1 開始是因為 tier = 0 已經在上一行用 !type 的 tier0 建立 baseline 了。
          read_ctrl_pos(type, tier, gain[type], &pv);  // 讀取「本 page type（type）」在當前 tier 的控制位置，使用 gain[type] 權重，結果寫入 pv（pivot/previous position）。
          if (!positive_ctrl_err(&sp, &pv))            // 用 positive_ctrl_err 檢查「sp 相對 pv 的控制誤差是否仍為正向」，若回傳 false：代表「sp 已經不需要再往更激進/更保護熱頁的方向調整」，或表示 sp 已不落後於 pv。
              break;                                   // 跳出迴圈：表示找到「不再需要提升 tier」的臨界點；後續會用目前的 tier（或上一個 tier）作為最終掃描策略/位置。
      }
  
      *tier_idx = tier - 1;  // 回傳需要保護的 tier index。
      return type;           // 回傳應優先掃描的 page 類型。
    }

    // inc_max_seq：增加一代，並初始化該代的直方圖。
    inline void inc_max_seq() {
      // 每次 max_seq 增加前，重設所有 type 的控制統計（不 carryover）。
      for (int type = 0; type < 2; type++)
        reset_ctrl_pos(type, false);
      
      max_seq++;  // 產生更新的一代，世代序號 +1（相當於整個世代視窗向前滑動）。
    }

    // try_to_inc_min_seq：檢查最老一代是否已經「空了」（代表那代的頁都被回收/搬走），空了就丟掉已清空的最老代，並將該類型 page 之 min_seq 前進（升代變年輕）。
    void try_to_inc_min_seq(bool can_swap) {
      int gen,type;
      bool success = false;  // 此變數未使用（可忽略）。
      int temp_min_seq[2];   // 用暫存陣列先算出「應該推進到哪」，最後再一次更新真正的 min_seq[]。

      // 複製暫存 anon、file 的 min_seq，待會推進才不會直接破壞原狀態。
      temp_min_seq[0] = min_seq[anon];
      temp_min_seq[1] = min_seq[file_backed];
      
      // 從不允許 swap 的類型 (!can_swap) 開始處理到另一個；如果不能 swap（can_swap=false），通常表示不能/不想處理 anon，那就只處理 file-backed；如果能 swap（can_swap=true），anon 與 file 都要一起考量，因此從 0 開始兩種都處理。
      for (type = !can_swap; type < 2; type++) {
        // 不能一直推 min_seq 推到追上 max_seq，否則世代數太少，「目前至少還有 MIN_NR_GENS + 1 代」才允許把最老那代丟掉。考慮前進。
        while (temp_min_seq[type] + MIN_NR_GENS <= max_seq) {
          gen = lru_gen_from_seq(temp_min_seq[type]);  // temp_min_seq[type] 是一個 seq（可能很大、一直成長），真正的 list bucket 是有限個（例如 4 個），所以要用 seq % MAX_NR_GENS（或類似）映到 gen。

          // 如果最老的那一代還有頁在裡面 → 代表還沒清空 → min_seq 不能前移，跳出 while 回到 for（換另一個 type）。
          if (!lru_gen[gen][type].empty()) {
            goto next;
          }

          temp_min_seq[type]++;  // 若 lru_gen[gen][type] 為空（頁面都被回收或移走），那就丟掉此空世代，把「最老世代」往前移一代，即 temp_min_seq 向前推。
        }

        // 是一個空語句，純粹讓 label 合法存在。
        next:
        ;
      }

      // 只有在 can_swap=true（兩種 type 都在運作）時才需要做「互相約束」，避免兩類型 page 的代數差距過大，使得某一邊跑太快或太慢。
      if (can_swap) {
        temp_min_seq[anon] = std::min(temp_min_seq[anon], temp_min_seq[file_backed]);         // 讓 anon 的 min_seq 不要比 file-backed 還新（不要更大）。
        temp_min_seq[file_backed] = std::max(temp_min_seq[anon], (int)min_seq[file_backed]);  // 下限保護：file-backed 的 min_seq 不落後 anon 且不比原本的 min_seq[file_backed] 更小。
      }

      // 實際更新 min_seq，並對有變動的 type 重置其控制器狀態（carryover）。
      for (type = !can_swap; type < 2; type++) {
        if (temp_min_seq[type] == min_seq[type])  // 如果算出來沒變，就跳過，避免不必要 reset。
          continue;
    
        reset_ctrl_pos(type, true);          // carryover 模式：將 hist 統計折半搬移，讓控制器平滑過渡；推進 min_seq 後，如果不 reset，控制器會拿「舊世代的統計」去控制「新世代」以致失真。
        min_seq[type] = temp_min_seq[type];  // 更新最老世代序號，此後 reclaim 就會把「新的最老世代」當作掃描起點。
      }
    }
    
    // reclaim_pages：真正執行回收頁面。    
    int reclaim_pages(int type, int tier_idx, int &nr_to_scan, int &scaned) {
      int gen = lru_gen_from_seq(min_seq[type]);  // 找出目前該 type 的最老一代（min_seq[type]）對應的 gen index。
      int seq = 0;        // 此變數未使用。
      int reclaimed = 0;  // 已回收頁數。

      // 若此 type 的世代數量 = MIN_NR_GENS（例如 2 代），就不進行回收（避免太激進）。
      if (get_nr_gens(max_seq, min_seq ,type) == MIN_NR_GENS) {
        return 0;
      }

      // 若最老一代的 list 為空，沒有老舊頁可回收，直接返回，不進行回收。
      if (lru_gen[gen][type].empty()) {
        // inc_min_seq();
        return reclaimed;
      }

      // 依 nr_to_scan 限制，做 i 輪從最老一代尾端（最舊）取 page 當候選頁 temp 處理。
      for (int i = 0 ; i < nr_to_scan ; i++) {
        auto temp = lru_gen[gen][type].back();            // 取出最老一代 list 的尾端 page（最舊）。
        int temp_gen = lru_gen_from_seq(temp.seq);        // 計算該 page 目前應該屬於哪個 gen（根據 temp.seq）。
        int refs = (temp.workingset ? 1 : 0) + temp.fre;  // 計算 refs = workingset + fre。
        int tier = lru_tier_from_refs(refs);              // 計算 tier。
        int hist = lru_gen_from_seq(min_seq[type]);       // 對應當前 min_seq 的 hist index。

        /* 以下先確保處理的是「老候選」→ 再依熱度決定升/留/丟。 */

        if (temp_gen != lru_gen_from_seq(min_seq[type])) {  // 若 temp 不是對應到最老世代，則該 page 帶有較新的 seq（被升級過）→ promote；seq：世代序號、邏輯"時間"，越大越新；gen：實際容器"位置" index，通常是 seq % MAX_NR_GENS（用 ring buffer 存多代）。
          lru_gen[temp_gen][type].push_front(temp);                                 // 將該頁 promote 到它應在的 gen 之頭部。
          map_lru_gen[temp_gen][type][temp.pfn] = lru_gen[temp_gen][type].begin();  // 更新對應 map 的 iterator。    
        }
        else if (tier > tier_idx || refs == MAX_REFS) {     // tier 超過保護線或 refs 已達上限 → 優先保護，promote 到次老一代。
          int new_gen = lru_gen_from_seq(min_seq[type]+1);
          temp.seq = min_seq[type]+1;                                               // seq 設為次老一代。
          clear_page_flags(temp);                                                   // 清 flags（重新開始累計）。
          lru_gen[new_gen][type].push_front(temp);                                  // 插入次老一代頭部。
          map_lru_gen[new_gen][type][temp.pfn] = lru_gen[new_gen][type].begin();    // 更新對應 map 的 iterator。 
          
          if (tier > 0)
            protected_pages[hist][type][tier - 1]++;                                // 統計該 tier 被保護次數。
        }
        else if (temp.referenced && temp.workingset) {      // 若 referenced 與 workingset 都為 true → 視為熱頁，promote 一代。
          int new_gen  = lru_gen_from_seq(min_seq[type]+1); 
          temp.seq = min_seq[type]+1;
          clear_page_flags(temp);
          lru_gen[new_gen][type].push_front(temp);
          map_lru_gen[new_gen][type][temp.pfn] = lru_gen[new_gen][type].begin(); 
        }
        else if (temp.referenced) {                        // 只有 referenced = true，有被用但沒強到要升級 → 仍留在最老一代，但移動到頭部（視為「再等一輪」）。
          int new_gen  = lru_gen_from_seq(min_seq[type]);
          temp.seq = min_seq[type]; 
          clear_page_flags(temp);
          lru_gen[new_gen][type].push_front(temp);
          map_lru_gen[new_gen][type][temp.pfn] = lru_gen[new_gen][type].begin(); 
        }
        else {                                             // temp.referenced = false 且 workingset 也沒特別 → 視為冷頁，紀錄要回收。
          // 模擬 refault：將被淘汰的 page 移到 shadow list（evicted_list），保存其 mata data 以判斷是否為 refault page。
          evicted_list[type].push_front(temp);
          evicted_map[type][temp.pfn] = evicted_list[type].begin();
          
          // 若 shadow list 過大，移除最舊的歷史紀錄。
          if (evicted_list[type].size() > max_evicted_list_size) {
            auto last = evicted_list[type].back();
            evicted_map[type].erase(last.pfn);
            evicted_list[type].pop_back();
          }

          evicted_pages[hist][type][tier]++;  // 在 evicted_pages 直方圖中記錄該 tier 被 evict 次數。
          reclaimed++;                        // 回收數量 +1。
        }
        scaned++;  // 累計掃描頁數。
        
        /* 以下不一定代表回收，而是代表「把這個候選頁從最老世代的原位置移除」，因為它可能被搬去新世代、新位置了。 */
        
        lru_gen[gen][type].pop_back();           // 從原本最老一代的尾端刪除此 page。
        map_lru_gen[gen][type].erase(temp.pfn);  // 從 map 中移除此 pfn 對應的 iterator。
        gen = lru_gen_from_seq(min_seq[type]);   // 更新 gen = 當前最老一代（避免 min_seq 向前推時用錯 Generation）。
        
        // 檢查是否沒有任何老舊 page 可以回收。
        if (lru_gen[gen][type].empty()) {
          // inc_min_seq();
          return reclaimed;
        }
      }
      
      return reclaimed;
    }
    
    
    // try_to_reclaim_pages：回收 page 的上層流程，決定回收量、回收類型、呼叫 reclaim_pages()。
    void try_to_reclaim_pages(enum water_mark mark, int swappiness) {
      int nr_to_scan = 0;   // 這次要掃描的頁數上限。
      int reclaimed = 0;    // 實際回收頁數。
      int scaned = 0;       // 實際掃描頁數。
      int type;             // 這次要回收的 page 類型（anon / file）。
      int tier;             // 要保護的 tier index。
      
      if (should_run_aging(swappiness)) {  // 先判斷是否需要 Aging（根據 young/old 比例與代數）。
        inc_max_seq();
      }

      if (!swappiness)          // 決定初始要優先回收哪一 page 類型，swappiness = 0 → 只回收 file-backed。
        type = file_backed;
      else if (min_seq[anon] < min_seq[file_backed])  // 若 swappiness = 1 且 anon 代數更老，優先回收 anon。
        type = anon;
      else
        type = get_type_to_scan(&tier, swappiness);   // 使用 PID 控制器判斷要回收哪一種。
      
      // 依照記憶體壓力水位，設定需要一次掃描多少頁面。
      if (mark == low)         
        nr_to_scan = 32;
      else if (mark == high)
        nr_to_scan = 64;
      else if (mark == full)  // full：掃 cache 的一部分 (10%)
        nr_to_scan = cache_max_size*0.1;
    
      // 最多嘗試兩次（anon / file 各一），看哪一種能回收到頁面。
      for (int i = 0 ; i < 2 ; i++) {
        if (tier < 0)
          tier = get_tier_idx(type);  // 取得要保護多少 tier 以上的 page。

        reclaimed = reclaim_pages(type ,tier, nr_to_scan, scaned);  // 實際對指定 type 執行 reclaim_pages()。
        
        if (reclaimed) {  // 一旦有回收到頁面，就可以結束這一輪。 
          break;
        }
        
        type = !type;  // 若這類型回收不到，就改換另一類型，再跑一次。
        tier = -1;
      }

      try_to_inc_min_seq(swappiness);  // 回收完畢後，嘗試將 min_seq 向前推（升代），也就是要判斷是否執行升代。
    }
    
    // total_nr_pages：計算目前 cache 中所有 Generation + type 的頁面數總和。
    int total_nr_pages() {
      int total;
      
      for (int type = 0 ; type < ANON_AND_FILE ; type++) {
        for (int gen = 0 ; gen < MAX_NR_GENS ; gen++) {
          total += lru_gen[gen][type].size();
        }
      }
 
      return total;
    }

    // cache_full：檢查 cache 是否已滿（頁數 >= cache_max_size）。
    bool cache_full() {
      int total = total_nr_pages();

      if (total >= std::floor(cache_max_size)) {
        return true;
      }
      return false;
    }  

    // cache_full：檢查目前使用量，若超過 0.7 / 0.9，啟動不同強度的 reclaim。
    void check_size(){
      int total = total_nr_pages();

      if (total > std::floor(cache_max_size*0.9)) {
        try_to_reclaim_pages(high, 60);     
      }
      else if (total > std::floor(cache_max_size*0.7)) {
        try_to_reclaim_pages(low, 60);     
      }
    }

    // shrink：主動強制將頁面數壓回 90% 以下，並列印前後數量。
    void shrink() {
      int total = total_nr_pages();
      printf("%d   ", total);

      while (total > std::floor(cache_max_size*0.9)) {
        try_to_reclaim_pages(full, 60);
        total = total_nr_pages();
      }
      printf("%d\n", total);
    }

    // access_page：對外的「存取一個頁面」介面，模擬 access + LRU/MGLRU 行為。
    void access_page(u64 pfn, int time, enum page_type type) {
      int gen_idx;
      int type_idx;

      // 先找此 PFN 是否在 cache 或 shadow 中。
      if (!find_page(pfn, gen_idx, type_idx)) {  // 完全找不到 → !false → true → 真正的新頁。
        add_new_page(pfn, time, type);           // 加入最新 Generation。

        // 若 cache 超過上限，就強制回收（full 模式）。
        while(cache_full()) {
          try_to_reclaim_pages(full, 60);
        }

        // 更新 miss 計數。
        if (type == anon)
          Anon_missCnt++;
        else
          File_missCnt++;

        MissCnt++;
      }
      else {                                     // 找到該頁面。
        if (gen_idx == shadow_hit) {                  // 若在 shadow list 中命中（refault 相關）。
          if (!is_refault_page(pfn, time, type_idx))  // 嘗試判斷是否 refault page，若不是 refault 就當作新頁加入 cache。
            add_new_page(pfn, time, type_idx);
         
          MissCnt++;                                  // shadow hit 仍視為 miss（需要從 disk / backing store 拿資料）。
          if (type == anon)
            Anon_missCnt++;
          else
            File_missCnt++;
        }
        else {                                        // 真正 cache hit：在 lru_gen 中找到。
          HitCnt++;
          if(type == anon)
            Anon_hitCnt++;
          else
            File_hitCnt++;

          update_page_metadata(time, pfn, gen_idx, type_idx);  // 更新 page 的 metadata（flags / tier / time / seq）。
        }
      }
    }

    // 取得目前 max_seq（最新世代序）。
    u64 get_max_seq() {
      return max_seq;
    }
    
    // 取得 anon 類型的 min_seq（最老世代序）。
    u64 get_min_anon_seq() {
      return min_seq[anon];
    }

    // 取得 file 類型的 min_seq（最老世代序）。
    u64 get_min_file_seq() {
      return min_seq[file_backed];
    }

private:
    u64 cache_max_size;                   // 模擬 cache 能容納的 page 數量上限。
    u64 max_seq = 1;                      // 當前最大的世代序號（最新一代）。
    u64 min_seq[ANON_AND_FILE] = {0,0};   // 兩種 type 的最老世代序號。

    // 每個 gen[type] 對應一條 std::list<page>，作為 MGLRU 的實體 LRU queue。
    std::list<page> lru_gen[MAX_NR_GENS][ANON_AND_FILE];
    // map_lru_gen[gen][type]：PFN -> 該 list 的 iterator，讓 access 可以 O(1) 找到頁面。
    std::map<u64, std::list<page>::iterator> map_lru_gen[MAX_NR_GENS][ANON_AND_FILE];

    /* 模擬 refaults 用的 shadow list */
    // evicted_list[type]：儲存被淘汰的頁面 metadata（PFN, seq, flags …）。
    std::list<page> evicted_list[ANON_AND_FILE];
    // evicted_map[type]：PFN -> evicted_list 對應 iterator，用於快速判斷 shadow hit。
    std::map<u64, std::list<page>::iterator> evicted_map[ANON_AND_FILE];

    static const int max_evicted_list_size = 262144; // shadow list 的最大長度（evicted list 上限）能保存 262144 個 evicted 頁。

    u64 avg_refaulted[ANON_AND_FILE][MAX_NR_TIERS] = {0};                  // PID 控制器用的平均統計值：過去的 refaulted 次數。
    u64 avg_total[ANON_AND_FILE][MAX_NR_TIERS] = {0};                      // 過去的 total（evict + protect）次數。
    u64 protected_pages[NR_HIST_GENS][ANON_AND_FILE][MAX_NR_TIERS] = {0};  // protected_pages[hist][type][tier]：此 hist 下被保護的頁數。
    u64 refaulted_pages[NR_HIST_GENS][ANON_AND_FILE][MAX_NR_TIERS] = {0};  // refaulted_pages：此 hist 的 refault 計數。
    u64 evicted_pages[NR_HIST_GENS][ANON_AND_FILE][MAX_NR_TIERS] = {0};    // evicted_pages：此 hist 的 evict 計數。
};