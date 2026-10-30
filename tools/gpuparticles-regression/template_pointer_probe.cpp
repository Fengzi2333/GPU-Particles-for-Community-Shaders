#include <vector>
#include <cstddef>
#include <cstdio>
struct Element { unsigned char bytes[192]; };
struct Mock {
 const void* recorded=nullptr; size_t size=0;
 void Update(const void* src,size_t bytes){recorded=src;size=bytes;}
 template<class T> void UpdateList(T const& src_data,size_t count){Update(&src_data,sizeof(T)*count);}
};
int main(){
 static_assert(sizeof(void*)==8); static_assert(sizeof(Element)==192);
 std::vector<Element> values(4); Mock m;
 m.UpdateList(values.data(),4);
 bool old=m.recorded!=values.data() && m.size==32;
 std::printf("OLD recorded_differs=%d size=%zu expected_payload=768\n",m.recorded!=values.data(),m.size);
 std::puts(old?"OLD_POINTER_FAIL_CONFIRMED":"OLD_REPRO_FAILED");
 m.Update(values.data(),768);
 bool direct=m.recorded==values.data() && m.size==768;
 std::printf("DIRECT address_matches=%d size=%zu\n",m.recorded==values.data(),m.size);
 std::puts(direct?"DIRECT_UPLOAD_PASS":"DIRECT_UPLOAD_FAIL");
 return old&&direct?0:1;
}