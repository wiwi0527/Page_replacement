
#define  SIZE_CACHE 262144
#define  BATCH_SIZE 262144

#include <iostream>
#include <algorithm> 
#include <list>
#include <vector>
#include <iterator>
#include <map>
#include "assert.h"
#include <math.h>
#include <unordered_map>
#include <unordered_set>
#include <deque>
#include <stdio.h>
#include<fstream>


typedef unsigned long long ll;


ll HitCnt ;
ll refault ;
ll MissCnt ; 

bool last_access = false ;


struct node {
    ll phy_addr;
    ll last_access_time ;
    bool ref;
    ll f;
    ll recency ;
    ll score ;

    node(ll a, int time) : phy_addr(a), last_access_time(time),  f(1), ref(false), recency(0), score(0) {}
    node(ll a, int time, ll _f, bool hit) : phy_addr(a), last_access_time(time), f(_f), ref(true), recency(0), score(0) {}
    void setf(ll _f) { f = _f; }
};


class LRU {
private:
    std::list<node> buffer ;                                 // 用來存一段 page 的 trace
    std::list<node> shadow_lru ;                             // LRU stack
    std::unordered_map<ll, int> shadow_lru_map ;             // 用來紀錄過去與現在的 LRU stack 有無重複的 page    key = page id, value = 存在幾個 
    std::multimap<double, std::list<node>::iterator> tree ;  // 紀錄 page 的淘汰分數                           key = page 淘汰分數, value = page node 的迭代器 
    std::unordered_map<ll, std::list<node>::iterator> map_;  // 用來快速遍歷 LRU stack 的 map 
    ll size_;                                                // cache size 
public:
    LRU() {}
    LRU(ll size) : size_(size) {}
    ~LRU() {}


    // 回收頁面 (當cache size 達到上限，強制回收一些頁面)
    bool reclaim_pages_ver2( int &dup ) {
      int i = 0 ;
      // 從樹的最後一個開始淘汰
      for( auto temp = tree.rbegin() ; temp != tree.rend() && i < floor(SIZE_CACHE*0.1) ; temp++) {
        if (tree.empty()) break;

        auto base = temp.base();
        if (base == tree.begin()) break; 

        
          auto base_it = std::prev(temp.base());
          auto iter = shadow_lru_map.find(base_it->second->phy_addr) ;
        
        // 過去的 LRU stack 與現在 LRU stack 存在相同的 page 淘汰掉過去 LRU stack 中的 page 不算是真的空出一頁的空間。
        if(  iter->second == 2 ){
          dup-- ;
          iter->second = 1 ;
          shadow_lru.erase(base_it->second) ;
          tree.erase(base_it) ;
        }
        // 只有過去的 LRU stack 擁有該 page ，所以淘汰掉此頁是真正空出一個 page 空間
        else {
          i++ ;
          shadow_lru.erase(base_it->second) ;
          map_.erase(base_it->second->phy_addr) ;
          tree.erase(base_it) ;
          shadow_lru_map.erase(iter) ;
        }

      } //
      return true ;
    } //

    // 例行性回收頁面
    void reclaim_pages_v2() {
      int i = 0 ;
      int round = 0 ;
      if( shadow_lru.size() > SIZE_CACHE*0.8 ) {
        round = shadow_lru.size() - SIZE_CACHE*0.8 ;
        while( i < round ) {
          auto tree_iter = tree.rbegin() ;
          auto base_it = std::prev(tree_iter.base());
          shadow_lru.erase(base_it->second) ;
          shadow_lru_map.erase(base_it->second->phy_addr) ;
          map_.erase(base_it->second->phy_addr) ;
          tree.erase(base_it) ;

          i++ ;
        } //
      }
    } //

    // 累積一段 page 的 trace ，到達一個 batch 上限時，做 LRU stack 重建
    void add_buffer( ll phys_addr, int time ) {
      node page(phys_addr,time) ;
      buffer.push_front(page) ;
      if(buffer.size() == BATCH_SIZE) {
        rebuild_lru_stack() ;
        buffer.clear() ;
      } //

    } //

    void bulid_tree( int round ) {
      int k = 0 ;
      int j = 0 ;
      //每一個頁面都需要打加權分數
      for( auto i = shadow_lru.rbegin() ; i != shadow_lru.rend() ; i++ ) {  
        double temp = 0.0 ;
        if( i->recency > SIZE_CACHE * 0.8 && i->f >= 2 ) {                    //深度高於總cache size 80％ 且頻率大於等於2 令其優先淘汰
          temp = static_cast<double>(i->recency) * i->f  ;
        }
        else if( (i->recency < SIZE_CACHE * 0.8 && i->recency > SIZE_CACHE * 0.5) && i->f >= 2 ) { //深度小於總cache size 80％ 且大於總cache size 50％  
                                                                                                   //且頻率大於等於2 // 中度 Recency 且頻率高，潛力熱頁，因保護
          temp = static_cast<double>(i->recency) / i->f;
        }
        else if( i->recency < SIZE_CACHE * 0.8 && i->recency > SIZE_CACHE * 0.5) {   //深度小於總cache size 80％ 且大於總cache size 50％  另其次等優先淘汰
          temp = static_cast<double>(i->recency) ;
        }
        else
          temp = static_cast<double>(i->recency) / log2(i->f+1);              //深度低於總cache size 80％ 保護其免於淘汰

          auto base_it = std::prev(i.base()) ;
          tree.insert(std::pair<double, std::list<node>::iterator>(temp , base_it) ) ;  // 插入樹以加權分為鍵值排序
        j++ ;
      }

    }

 


    void rebuild_lru_stack() {
      std::unordered_set<ll> seen ;  // 本次 LRU hash 集合 (紀錄該page 有無在現在 LRU stack 存在) 
      std::list<node> current_lru ;  // 本次LRU stack
      int duplicate = 0 ;
      int current_recency = 1 ;      // page 在 LRU stack 的深度


      for ( auto it = buffer.begin() ; it != buffer.end() ; it++ ) {  
        // 本次與過去 LRU 歷史有無超出 cache size 上限 
        // 超出必須淘汰 history LRU stack 資訊     
        if ((shadow_lru.size() + current_lru.size()-duplicate) > size_) { 
            reclaim_pages_ver2(duplicate) ; // 淘汰過去 LRU 頁面
        } // if()


        auto map_iter = shadow_lru_map.find(it->phy_addr) ;
        int count = seen.count(it->phy_addr) ;

        // 檢查本次與過去 LRU 歷史有無出現  本次無出現過去有
        // 假設在 seen 裡面存在，即該 page 存在在現在的 LRU stack
        // 假設在 shadow_lru_map 裡面存在且 map_iter->second == 1 (及過去的 LRU stack 已存在該 page )
        //                               map_iter->second == 2 (及過去與現在的 LRU stack 都存在該 page )
        if ( !count && map_iter != shadow_lru_map.end() ) {  
          auto shadow_lru_map_iter = map_.find(it->phy_addr) ; // 一個迭代器指向該 page node 
          node page(it->phy_addr, it->last_access_time) ;      // 構件一個新的 page 
          page.recency = current_recency ;            // 更新該 page LRU 深度 
          page.f = shadow_lru_map_iter->second->f+1 ; // 更新該 page 使用頻率

          current_lru.push_back(page) ;       // 將此 page 放置到本次 LRU stack 底部
          map_[it->phy_addr]= std::prev(current_lru.end()) ; // 將 map 中，value中的迭代器指向這一個新的 page node 
          seen.insert(it->phy_addr) ;         // 加入本次 LRU hash set
          map_iter->second++ ;                // 更新整個 LRU hash map 資料 (包含過去與現在)
        
          current_recency++ ;                 // 增加深度
          HitCnt++ ;                          // 命中
          duplicate++ ;                       // 紀錄本次與過去 LRU 重複頁面個數
        }
        else if ( !count && map_iter == shadow_lru_map.end()) {   // 過去與現在都沒有出現
          node page(it->phy_addr, it->last_access_time) ;  // 構件一個新的 page 
          page.recency = current_recency ;         // 更新該 page LRU 深度 
          page.f = 1 ;                             // 更新該 page 使用頻率

          current_lru.push_back(page) ;            // 將此 page 放置到本次 LRU stack 底部
          map_[it->phy_addr] = std::prev(current_lru.end()) ; // 將 map 中，value中的迭代器指向這一個新的 page node 
          seen.insert(it->phy_addr) ;               // 加入本次 LRU hash set
          shadow_lru_map.insert({it->phy_addr, 1}); // 加入 history LRU hash map 資料 (包含過去與現在)

          current_recency++ ;                       // 增加深度
          MissCnt++ ;                               // 未命中
        }  
        else if( count && map_iter != shadow_lru_map.end()) {    // 都有出現

          auto map_iter = map_.find(it->phy_addr) ;      // 更新該頁面使用頻率
          map_iter->second->f++ ;

          HitCnt++ ;                                     // 命中
        }
        
    }
    
     // 合併本次 LRU 與 過去 LRU
      while(  shadow_lru.size() != 0  ) {         
        auto temp = shadow_lru.front() ;                  // 構件一個 temp page
        auto iter = shadow_lru_map.find(temp.phy_addr) ;  // 宣告一個迭代器
        if( iter == shadow_lru_map.end())
          continue;

        int val = iter->second;
        // 過去與現在的 LRU stack 只存在一個，將其合併至本次LRU
        if (val == 1 ){                          
            temp.recency = current_recency ;    
            current_lru.push_back(temp) ;                         // 將此 temp page 插入到先現在 LRU stack 的尾端
            map_[temp.phy_addr] = std::prev(current_lru.end()) ;  // 將 map 中，value中的迭代器重新指向該 page node 
            current_recency++ ;                                               
        }  
        // 過去與現在的 LRU stack 存在二個，無須合併至本次 LRU stack (合併的話會有兩個一樣的page，這樣不行)
        else {
            iter->second = 1  ;
        }
            //   }
        shadow_lru.pop_front() ;
      } //

      // 拿到完整的 LRU stack 並將它移到 shadow_lru
      shadow_lru.swap(current_lru);
      tree.clear() ;                  // 清除上一次的淘汰樹
      bulid_tree(1) ;                 // 建樹以供後續淘汰使用
    }

    void print_stack(){
      int k = 0 ;
      for( auto i = shadow_lru.rbegin(); i != shadow_lru.rend() ; i++ ) {
        // if( i->f >= 2 && i->recency > 0 ) 
          if( k < 100) 
            printf( "k = %d PA:%lld  Recency:%lld  Frequency:%lld\n ", k, i->phy_addr, i->recency, i->f ) ;
          k++ ;
      }
      std::cin.get(); 
    } //

    void print_stack(int number){
      int k = 0 ;
      for( auto i = shadow_lru.rbegin(); i != shadow_lru.rend() ; i++ ) {
          if( k < number && i->f >= 2) 
            printf( "k = %d PA:%lld  Recency:%lld  Frequency:%lld\n ", k, i->phy_addr, i->recency, i->f ) ;
          k++ ;
      }
      std::cin.get(); 
    } //


    // ll Len() {
    //     return lru_.size();
    // } // Len()

    // ll map_size(){
    //   return map_.size() ;
    // }

    void Accesspage(ll phy_addr, int time )  {
      add_buffer(phy_addr,time) ;
    } // void()

};

