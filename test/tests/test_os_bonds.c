#include "../main/os_bonds.c"
#include <assert.h>
#include <stdio.h>
struct mock_hs_cfg ble_hs_cfg;
static struct { nvs_handle_t ns;char key[16];unsigned char data[sizeof(saved_t)];size_t size;bool used; } rows[64];
static bool fail_commit;
static unsigned fallback;
static ble_addr_t a={.type=0,.val={1,2,3,4,5,6}},b={.type=0,.val={0x23,0x78,0xc7,0x8e,0x19,0xac}};
unsigned os_profile_active(void) { return 0; }
esp_err_t nvs_open(const char *s,int mode,nvs_handle_t *h) { (void)mode;*h=!strcmp(s,"oskeys_ubuntu")?1:2;return ESP_OK; }
esp_err_t nvs_get_blob(nvs_handle_t h,const char *k,void *p,size_t *n) {
    for(unsigned i=0;i<64;++i) if(rows[i].used && rows[i].ns==h && !strcmp(rows[i].key,k)) {
        if(*n<rows[i].size) return ESP_FAIL;
        *n=rows[i].size;memcpy(p,rows[i].data,*n);return ESP_OK;
    } return ESP_ERR_NVS_NOT_FOUND;
}
esp_err_t nvs_set_blob(nvs_handle_t h,const char *k,const void *p,size_t n) {
    if(fail_commit) return ESP_FAIL;
    unsigned free_row=64;
    for(unsigned i=0;i<64;++i) {
        if(rows[i].used && rows[i].ns==h && !strcmp(rows[i].key,k)) {free_row=i;break;}
        if(!rows[i].used && free_row==64) free_row=i;
    }
    if(free_row==64 || n>sizeof(rows[0].data)) return ESP_FAIL;
    rows[free_row].used=true;rows[free_row].ns=h;rows[free_row].size=n;
    snprintf(rows[free_row].key,16,"%s",k);memcpy(rows[free_row].data,p,n);return ESP_OK;
}
esp_err_t nvs_get_u8(nvs_handle_t h,const char *k,uint8_t *v) {size_t n=1;return nvs_get_blob(h,k,v,&n);}
esp_err_t nvs_commit(nvs_handle_t h) { (void)h;return fail_commit?ESP_FAIL:ESP_OK; }
esp_err_t nvs_erase_key(nvs_handle_t h,const char *k) {
    for(unsigned i=0;i<64;++i) if(rows[i].used && rows[i].ns==h && !strcmp(rows[i].key,k)) {
        rows[i].used=false;return ESP_OK;
    } return ESP_ERR_NVS_NOT_FOUND;
}
static int rd(int t,const union ble_store_key *k,union ble_store_value *v) {
    ++fallback;(void)t;memset(v,0,sizeof(*v));
    if(!same(&k->sec.peer_addr,&a)) return BLE_HS_ENOENT;
    v->sec.peer_addr=a;v->sec.ltk_present=1;v->sec.ltk[0]=11;return 0;
}
static int wr(int t,const union ble_store_value *v) { (void)t;(void)v;++fallback;return 123; }
static int del(int t,const union ble_store_key *k) { (void)t;(void)k;++fallback;return BLE_HS_ENOENT; }
static unsigned read_key(ble_addr_t addr) {
    union ble_store_key k={.sec={.peer_addr=addr}};union ble_store_value v;
    assert(!read_bond(BLE_STORE_OBJ_TYPE_OUR_SEC,&k,&v));return v.sec.ltk[0];
}
static void write_key(ble_addr_t addr,unsigned value) {
    union ble_store_value v={.sec={.peer_addr=addr,.ltk_present=1}};v.sec.ltk[0]=value;
    assert(!write_bond(BLE_STORE_OBJ_TYPE_OUR_SEC,&v));assert(!write_bond(BLE_STORE_OBJ_TYPE_PEER_SEC,&v));
}
static void reboot(void) { assert(os_bonds_init()==ESP_OK);os_bonds_install();os_bonds_install(); }
int main(void) {
    ble_hs_cfg.store_read_cb=rd;ble_hs_cfg.store_write_cb=wr;ble_hs_cfg.store_delete_cb=del;
    // Legacy B contains two OS credentials; A's standard store has one.
    struct ble_store_value_sec legacy={.peer_addr=b,.ltk_present=1};
    const char *keys[2][2]={{"u_our_v1","u_peer_v1"},{"w_our_v1","w_peer_v1"}};
    for(unsigned n=0;n<2;++n) for(unsigned k=0;k<2;++k) {legacy.ltk[0]=21+n;assert(!nvs_set_blob(2,keys[n][k],&legacy,sizeof(legacy)));}
    uint8_t last=1;assert(!nvs_set_blob(2,"last_ok",&last,1));
    reboot();
    assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==11);
    assert(os_bonds_begin(&b,1,false,-1) && read_key(b)==22);
    os_bonds_failed(0,0x208);os_bonds_failed(0,0x213);assert(!find(&a)->failed);
    os_bonds_failed(1,0x23d);os_bonds_failed(1,0x23d);assert(find(&b)->failed==2 && !find(&a)->failed);
    os_bonds_end(1);assert(os_bonds_begin(&b,1,false,-1) && read_key(b)==21);assert(os_bonds_success(&b));
    // Add A's second OS without replacing its imported key or needing any name.
    os_bonds_end(0);assert(os_bonds_begin(&a,0,true,-1));assert(find(&a)->selected==1);
    assert(!os_bonds_ready(&a));write_key(a,12);assert(os_bonds_success(&a));
    reboot();assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==12);
    assert(os_bonds_begin(&b,1,false,-1) && read_key(b)==21);
    os_bonds_failed(0,0x23d);os_bonds_end(0);assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==11);assert(os_bonds_success(&a));
    reboot();assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==11);
    os_bonds_failed(0,0x205);os_bonds_end(0);assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==12);
    os_bonds_failed(0,0x206);os_bonds_end(0);assert(!os_bonds_begin(&a,0,false,-1));
    os_bonds_retry();assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==11);
    union ble_store_value v={.sec={.peer_addr=a,.ltk_present=1}};v.sec.ltk[0]=99;
    assert(write_bond(1,&v)==BLE_HS_ESTORE_FAIL);
    union ble_store_key k={.sec={.peer_addr=a}};assert(delete_bond(1,&k)==BLE_HS_ENOENT);
    // Full profiles never silently overwrite. Explicit replacement is staged.
    os_bonds_end(0);assert(!os_bonds_begin(&a,0,true,-1));
    assert(os_bonds_begin(&a,0,true,1));write_key(a,99);os_bonds_end(0);
    assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==11);
    os_bonds_failed(0,0x23d);os_bonds_end(0);assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==12);
    os_bonds_end(0);assert(os_bonds_begin(&a,0,true,1));write_key(a,99);
    fail_commit=true;assert(!os_bonds_success(&a));fail_commit=false;os_bonds_end(0);
    reboot();assert(os_bonds_begin(&a,0,true,1));write_key(a,13);assert(os_bonds_success(&a));
    reboot();assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==13);
    assert(os_bonds_begin(&b,1,false,-1) && read_key(b)==21);
    // A-only forget remains forgotten across boots, even with old native keys.
    assert(!os_bonds_forget(&a));reboot();assert(!os_bonds_begin(&a,0,false,-1));
    assert(os_bonds_begin(&b,1,false,-1) && read_key(b)==21);
    assert(os_bonds_begin(&a,0,true,-1));write_key(a,31);assert(os_bonds_success(&a));
    os_bonds_end(0);assert(os_bonds_begin(&a,0,true,-1));write_key(a,32);assert(os_bonds_success(&a));
    // Forget B does not resurrect the legacy B namespace either.
    assert(!os_bonds_forget(&b));reboot();assert(!os_bonds_begin(&b,1,false,-1));
    assert(os_bonds_begin(&a,0,false,-1) && read_key(a)==32);
    puts("A/B OS bonds: migration, isolation, bidirectional retry, staged enrollment, reboot, failure and forget passed");
}
