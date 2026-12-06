#include "os_bonds.h"
#include "os_profile.h"
#include "host/ble_store.h"
#include "nvs.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#define MAX_IDENTITIES 8
#define VERSION 1
// Kept ONLY to migrate the old B-specific storage; routing has no fixed address/name.
static const uint8_t legacy_laptop[6]={0x23,0x78,0xc7,0x8e,0x19,0xac};
typedef struct {
    uint8_t version, preferred, present[2][2];
    struct ble_store_value_sec sec[2][2]; // profile, OUR/PEER
} saved_t;
typedef struct {
    bool used, enrolling, key_used, failure_recorded;
    ble_addr_t addr;
    int selected, slot;
    unsigned failed;
    saved_t saved, staged;
} identity_t;
static identity_t identities[MAX_IDENTITIES];
static nvs_handle_t db, legacy_db;
static ble_store_read_fn *base_read;
static ble_store_write_fn *base_write;
static ble_store_delete_fn *base_delete;
static bool same(const ble_addr_t *a,const ble_addr_t *b)
{ return a->type==b->type && !memcmp(a->val,b->val,6); }
static bool security(int type)
{ return type==BLE_STORE_OBJ_TYPE_OUR_SEC || type==BLE_STORE_OBJ_TYPE_PEER_SEC; }
static unsigned kind(int type) { return type==BLE_STORE_OBJ_TYPE_OUR_SEC?0:1; }
static identity_t *find(const ble_addr_t *a)
{
    for(unsigned i=0;i<MAX_IDENTITIES;++i) if(identities[i].used && same(a,&identities[i].addr)) return &identities[i];
    return NULL;
}
static void record_key(const ble_addr_t *a,char key[16])
{ snprintf(key,16,"%02x%02x%02x%02x%02x%02x%02x",a->type,a->val[0],a->val[1],a->val[2],a->val[3],a->val[4],a->val[5]); }
static esp_err_t persist(identity_t *p,const saved_t *s)
{
    char key[16];record_key(&p->addr,key);
    esp_err_t err=nvs_set_blob(db,key,s,sizeof(*s));
    if(err==ESP_OK) err=nvs_commit(db);
    return err;
}
static identity_t *load(const ble_addr_t *addr)
{
    identity_t *p=find(addr);if(p) return p;
    for(unsigned i=0;i<MAX_IDENTITIES;++i) if(!identities[i].used) { p=&identities[i];break; }
    // Forgotten/previously connected identities need not occupy RAM forever.
    if(!p) for(unsigned i=0;i<MAX_IDENTITIES;++i)
        if(identities[i].slot<0) { p=&identities[i];break; }
    if(!p) return NULL;
    memset(p,0,sizeof(*p));p->addr=*addr;p->selected=-1;p->slot=-1;
    char key[16];record_key(addr,key);size_t size=sizeof(p->saved);
    esp_err_t err=nvs_get_blob(db,key,&p->saved,&size);
    if(err==ESP_ERR_NVS_NOT_FOUND) {
        p->saved.version=VERSION;
        bool legacy=addr->type==BLE_ADDR_PUBLIC && !memcmp(addr->val,legacy_laptop,6);
        if(legacy) {
            const char *keys[2][2]={{"u_our_v1","u_peer_v1"},{"w_our_v1","w_peer_v1"}};
            for(unsigned n=0;n<2;++n) for(unsigned k=0;k<2;++k) {
                size=sizeof(p->saved.sec[n][k]);
                err=nvs_get_blob(legacy_db,keys[n][k],&p->saved.sec[n][k],&size);
                if(err==ESP_ERR_NVS_NOT_FOUND) continue;
                if(err!=ESP_OK || size!=sizeof(p->saved.sec[n][k]) || !same(addr,&p->saved.sec[n][k].peer_addr)) return NULL;
                p->saved.present[n][k]=1;
            }
            uint8_t last=0;err=nvs_get_u8(legacy_db,"last_ok",&last);
            if(err!=ESP_OK && err!=ESP_ERR_NVS_NOT_FOUND) return NULL;
            if(last<2) p->saved.preferred=last;
        } else if(base_read) {
            union ble_store_key lookup={0};lookup.sec.peer_addr=*addr;
            for(unsigned k=0;k<2;++k) {
                union ble_store_value value;
                int rc=base_read(k?BLE_STORE_OBJ_TYPE_PEER_SEC:BLE_STORE_OBJ_TYPE_OUR_SEC,&lookup,&value);
                if(rc==BLE_HS_ENOENT) continue;
                if(rc || !same(addr,&value.sec.peer_addr)) return NULL;
                p->saved.sec[0][k]=value.sec;p->saved.present[0][k]=1;
            }
        }
        if(persist(p,&p->saved)!=ESP_OK) return NULL; // Includes empty tombstone, never silently reimport.
    } else if(err!=ESP_OK || size!=sizeof(p->saved) || p->saved.version!=VERSION || p->saved.preferred>1) return NULL;
    for(unsigned n=0;n<2;++n) for(unsigned k=0;k<2;++k)
        if(p->saved.present[n][k] && !same(addr,&p->saved.sec[n][k].peer_addr)) return NULL;
    p->used=true;return p;
}
static int read_bond(int type,const union ble_store_key *key,union ble_store_value *value)
{
    identity_t *p=security(type)?find(&key->sec.peer_addr):NULL;
    if(!p) return base_read(type,key,value);
    if(p->selected<0 || key->sec.idx) return BLE_HS_ENOENT;
    saved_t *s=p->enrolling?&p->staged:&p->saved;
    if(!s->present[p->selected][kind(type)]) return BLE_HS_ENOENT;
    memset(value,0,sizeof(*value));value->sec=s->sec[p->selected][kind(type)];
    if(!p->enrolling && type==BLE_STORE_OBJ_TYPE_OUR_SEC) p->key_used=true;
    return 0;
}
static int write_bond(int type,const union ble_store_value *value)
{
    identity_t *p=security(type)?find(&value->sec.peer_addr):NULL;
    if(!p) return base_write(type,value);
    if(p->selected<0) return BLE_HS_ESTORE_FAIL;
    unsigned n=p->selected,k=kind(type);
    if(p->enrolling) {
        p->staged.sec[n][k]=value->sec;p->staged.present[n][k]=1;
        return 0; // Commit the complete enrollment only after authenticated ENC_CHANGE.
    }
    const struct ble_store_value_sec *old=&p->saved.sec[n][k];
    if(!p->saved.present[n][k] || old->ltk_present!=value->sec.ltk_present || memcmp(old->ltk,value->sec.ltk,sizeof(old->ltk))) return BLE_HS_ESTORE_FAIL;
    saved_t next=p->saved;next.sec[n][k]=value->sec;
    if(persist(p,&next)!=ESP_OK) return BLE_HS_ESTORE_FAIL;
    p->saved=next;return 0;
}
static int delete_bond(int type,const union ble_store_key *key)
{
    identity_t *p=security(type)?find(&key->sec.peer_addr):NULL;
    if(!p) return base_delete(type,key);
    if(p->selected<0) return base_delete(type,key); // Explicit forget leaves an empty tombstone.
    if(!p->enrolling || key->sec.idx) return BLE_HS_ENOENT;
    unsigned k=kind(type);p->staged.present[p->selected][k]=0;
    memset(&p->staged.sec[p->selected][k],0,sizeof(p->staged.sec[0][0]));return 0;
}
esp_err_t os_bonds_init(void)
{
    memset(identities,0,sizeof(identities));
    esp_err_t err=nvs_open(os_profile_active()?"oskeys_windows":"oskeys_ubuntu",NVS_READWRITE,&db);
    if(err!=ESP_OK) return err;
    return nvs_open(os_profile_active()?"b_os_windows":"b_os_ubuntu",NVS_READWRITE,&legacy_db);
}
void os_bonds_install(void)
{
    if(ble_hs_cfg.store_read_cb==read_bond) return;
    base_read=ble_hs_cfg.store_read_cb;base_write=ble_hs_cfg.store_write_cb;base_delete=ble_hs_cfg.store_delete_cb;
    ble_hs_cfg.store_read_cb=read_bond;ble_hs_cfg.store_write_cb=write_bond;ble_hs_cfg.store_delete_cb=delete_bond;
}
bool os_bonds_begin(const ble_addr_t *addr,unsigned slot,bool enroll,int profile)
{
    identity_t *p=load(addr);
    if(!p || slot>1) { ESP_LOGE("os_bonds","Cannot load/save OS keys; existing bonds retained");return false; }
    p->slot=slot;p->enrolling=enroll;p->key_used=p->failure_recorded=false;p->selected=-1;
    if(enroll) {
        if(profile>=0 && profile<2) p->selected=profile;
        else for(unsigned n=0;n<2;++n) if(!p->saved.present[n][0] && !p->saved.present[n][1]) { p->selected=n;break; }
        if(p->selected<0) {
            ESP_LOGW("os_bonds","PC %c has two keys; use pair %c 1 or pair %c 2 to replace one explicitly",'A'+slot,'a'+slot,'a'+slot);
            p->enrolling=false;return false;
        }
        p->staged=p->saved;
        memset(p->staged.present[p->selected],0,sizeof(p->staged.present[0]));
        memset(p->staged.sec[p->selected],0,sizeof(p->staged.sec[0]));
        ESP_LOGI("os_bonds","PC %c enrolling key %d; other saved key retained",'A'+slot,p->selected+1);
        return true;
    }
    for(unsigned n=0;n<2;++n) {
        unsigned candidate=p->saved.preferred^n;
        if(!(p->failed&(1u<<candidate)) && p->saved.present[candidate][0] && p->saved.sec[candidate][0].ltk_present) {
            p->selected=candidate;
            ESP_LOGI("os_bonds","PC %c trying saved key %u; name lookup follows authentication",'A'+slot,candidate+1);return true;
        }
    }
    ESP_LOGW("os_bonds","PC %c no untried saved key; use os retry, or pair %c for enrollment",'A'+slot,'a'+slot);return false;
}
bool os_bonds_ready(const ble_addr_t *addr)
{
    identity_t *p=find(addr);if(!p || p->selected<0) return false;
    saved_t *s=p->enrolling?&p->staged:&p->saved;
    return s->present[p->selected][0] && s->sec[p->selected][0].ltk_present;
}
bool os_bonds_success(const ble_addr_t *addr)
{
    identity_t *p=find(addr);if(!os_bonds_ready(addr)) return false;
    saved_t next=p->enrolling?p->staged:p->saved;next.preferred=p->selected;
    if(memcmp(&next,&p->saved,sizeof(next)) && persist(p,&next)!=ESP_OK) return false;
    p->saved=next;p->enrolling=false;p->failed=0;p->key_used=p->failure_recorded=false;
    ESP_LOGI("os_bonds","PC %c authenticated with key %d",'A'+p->slot,p->selected+1);return true;
}
void os_bonds_failed(unsigned slot,int reason)
{
    for(unsigned i=0;i<MAX_IDENTITIES;++i) {
        identity_t *p=&identities[i];
        if(!p->used || p->slot!=(int)slot || p->enrolling || p->selected<0 || !p->key_used || p->failure_recorded) continue;
        if(reason!=0x205 && reason!=0x206 && reason!=0x23d) continue;
        p->failed|=1u<<p->selected;p->failure_recorded=true;
        ESP_LOGW("os_bonds","PC %c key %d authentication failed; next reconnect may try the other key",'A'+slot,p->selected+1);
    }
}
void os_bonds_end(unsigned slot)
{
    for(unsigned i=0;i<MAX_IDENTITIES;++i) if(identities[i].used && identities[i].slot==(int)slot) {
        identities[i].enrolling=false;identities[i].selected=-1;identities[i].slot=-1;
        memset(&identities[i].staged,0,sizeof(identities[i].staged));
    }
}
void os_bonds_retry(void)
{ for(unsigned i=0;i<MAX_IDENTITIES;++i) identities[i].failed=0; }
esp_err_t os_bonds_forget(const ble_addr_t *addr)
{
    identity_t *p=load(addr);if(!p) return ESP_FAIL;
    saved_t empty={.version=VERSION};
    esp_err_t err=persist(p,&empty);if(err!=ESP_OK) return err;
    p->saved=empty;p->staged=empty;p->selected=-1;p->enrolling=false;p->failed=0;
    union ble_store_key key={0};key.sec.peer_addr=*addr;
    for(unsigned k=0;k<2;++k) {
        int rc=base_delete(k?BLE_STORE_OBJ_TYPE_PEER_SEC:BLE_STORE_OBJ_TYPE_OUR_SEC,&key);
        if(rc && rc!=BLE_HS_ENOENT) return ESP_FAIL;
    }
    if(addr->type==BLE_ADDR_PUBLIC && !memcmp(addr->val,legacy_laptop,6)) {
        const char *keys[]={"u_our_v1","u_peer_v1","w_our_v1","w_peer_v1","last_ok"};
        for(unsigned i=0;i<5;++i) {
            err=nvs_erase_key(legacy_db,keys[i]);
            if(err!=ESP_OK && err!=ESP_ERR_NVS_NOT_FOUND) return err;
        }
        if((err=nvs_commit(legacy_db))!=ESP_OK) return err;
    }
    return ESP_OK;
}
