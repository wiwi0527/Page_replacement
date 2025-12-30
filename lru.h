
#define  SIZE_CACHE 262144           // 設定記憶體大小的參數，即快取可放入之頁數（1GB/1page = 1GB/4096B = 262144 個 page； 256MB = 65536）

#include <iostream>                  // 引入 C++ 標準程式庫的 輸入/輸出串流，可用 std::cout、std::cin、std::endl 等。
#include <algorithm>                 // 引入泛用演算法（std::find, std::sort, std::remove_if…），供容器操作時使用。
#include <list>                      // 引入 std::list（雙向鏈結串列）容器；常用來實作 LRU 的「順序佇列」（頭=最新、尾=最舊）。
#include <vector>                    // 引入 std::vector（動態陣列）；可能用於暫存、輸出或批次操作。
#include <iterator>                  // 引入迭代器工具（例如 std::next, std::prev, 以及插入迭代器）；和容器/演算法搭配。
#include <map>                       // 引入 std::map 在 LRU 中常用 map 將「頁框號 → list 節點 iterator」做索引，以快速查找。
#include <fstream>                   // 引入檔案串流 std::ifstream/std::ofstream，可讀寫檔案（例如讀取位址追蹤檔）。

typedef unsigned long long ll;


ll HitCnt ;                         // 命中記憶體次數。
ll MissCnt ;                        // 未命中記憶體次數。

// 快取中的頁面。
struct node {
    ll phy_addr;                    // 記憶體位址（physical frame number）。
    ll last_access_time ;           // 上次命中的虛擬時間，也就是最近一次被存取的時間。
    ll f;                           // 命中的頻率、次數。

    // constructor（建構子）。
    node(ll a, int time) : phy_addr(a), last_access_time(time),  f(1) {}         // 建構子 #1：傳入頁框號 a 與時間 time 建立節點；把 f 初始化為 1（首次加入即視為被使用一次）。
    node(ll a, int time, ll _f) : phy_addr(a), last_access_time(time), f(_f) {}  // 建構子 #2：可自訂頻率 _f；用初始化列表直接給三個成員值，避免先預設再賦值的額外動作。

};

// 宣告一個 LRU 快取類別。
class LRU {
public:
    // 預設 constructor（建構子），什麼都不做（size_ 也沒設；若用它要小心）。
    LRU() {}
    // 指定快取可容納的頁數上限給 size_。
    LRU(ll size) : size_(size) {}
    // destructor（解構子）；成員容器自動釋放，無自訂動作。
    ~LRU() {}


    // 將不在快取中的新頁面放進 LRU。
    void Add(ll phy_addr, int time ) {

        // 宣告一個新的 page，以頁框號 + 時間戳建立一個節點；f 初始為 1（在 node 建構子內）。
        node page(phy_addr, time );

        // 將新的 page 放進 LRU stack 的頂端。
        lru_.push_front(page);

        // 在 map_ 登記：key=頁框號，value=剛剛插入節點的迭代器（指向 lru_ 的頭），之後可 O(logN)（std::map）直接找到該節點位置。
        map_[phy_addr] = lru_.begin();

        // 如果 LRU stack 容量達到上限，淘汰舊的頁面（一次從尾端清 10%）。
        if (lru_.size() == size_) {
            int free_max = SIZE_CACHE*0.1 ;
            for( int i = 0 ; i < free_max ; i++ ) {
                auto key = lru_.back();    // 取尾端（最久未用）的節點。
                lru_.pop_back() ;          // 將其從 LRU 刪除。
                map_.erase(key.phy_addr) ; // 從 map_ 刪掉索引。
            }
        }

    }


    // 提供一個週期性回收 API：當目前使用量過高時，把 LRU 壓回到 80% 容量。
    void reclaim_pages() {
      int round = 0 ;

      // 印出現在 LRU 在回收前有多少頁面。
      printf("%ld  ", lru_.size()) ;

      // 如果 free page 數量不夠就淘汰舊頁面，讓 free page 數量達到 LRU stack 空間的 20％；也就是如果目前使用量 > 0.8×容量，就把多出的部分從尾端（最舊）丟掉。
      if( lru_.size() > SIZE_CACHE*0.8 ) {
        round = lru_.size() - SIZE_CACHE*0.8 ;
        for( int i = 0 ; i < round ; i++ ) {
          auto key = lru_.back() ;
          lru_.pop_back() ;
          map_.erase(key.phy_addr) ;
        }
      }

      // 印出現在 LRU 在回收後有多少頁面。
      printf("%ld  \n", lru_.size()) ;
    
    } 

    // 查詢頁面是否命中（檢查頁框號 key 是否在快取）並搬移頁面。
    void Get(ll key, int time) {
        // 利用 map 快速搜尋該頁面是否已存在 LRU stack；std::map::find 為 O(logN)。
        auto it = map_.find(key);

        // Hit 即存在 -> 更新 page 資料結構並將其搬移至 LRU stack 頂端。
        if( it != map_.end() ) {
          node page(map_[key]->phy_addr, time, (it->second->f + 1) ); // 建立一個新的 node，頁框號相同、時間更新為 time、命中次數 f+1。

          lru_.erase(it->second);   // 把舊節點從 lru_ 移除。
          lru_.push_front(page);    // 再把新節點放到前端（MRU）。
          map_[key] = lru_.begin(); // 更新 map_ 指向新頭。
          
          HitCnt++ ; // 命中該記憶體，命中次數++。
        }
        else {  // Miss 即不存在 -> 呼叫 Add 插入新的頁面，再把 MissCnt+1。
         Add(key, time ) ;

         MissCnt++; // 未命中該記憶體，未命中次數++。
        }

    }

    // 目前快取中的頁數（size_t 轉回 ll）。
    ll Len() {
        return lru_.size();
    }

    // map_ 中的索引數量（應與 Len() 一致）。
    ll map_size(){
      return map_.size() ;
    }

    // 封裝一層，用於主程式直接呼叫；語意上代表「存取該頁」。
    void Accesspage(ll phy_addr, int time )  {      
      Get(phy_addr, time) ;
    }


private:
    std::list<node> lru_ ; // lru_：LRU stack 雙向鏈結串列，維護最近性順序（前=新，後=舊）。
    std::map<ll, std::list<node>::iterator> map_; // LRU stack 之 map_：頁框號 → lru_ 節點迭代器，用來快速定位節點以便搬動/刪除。
    ll size_; // 此快取的容量上限（建構子設定）。
};
