/* Save data: when a save was last written (the load list's focus and the menu's last autosave). */
#undef NDEBUG /* the checks are asserts; release builds define NDEBUG */
#include "../src/runtime_savedata.c"
#include <assert.h>
#include <utime.h>

/* Times near 1970 come back from the Windows CRT stat() as -1 west of UTC: use present-day ones. */
#define T(x) ((time_t)1700000000+(x))
static char user_dir[256];
const char *runtime_file_user_dir(void) { return user_dir; }
int runtime_file_mount(const char *guest, const char *host) { (void)guest; (void)host; return 0; }
void runtime_file_unmount(const char *point) { (void)point; }
uintptr_t runtime_lookup(const RuntimeExport *table, size_t count, const char *nid) { (void)table; (void)count; (void)nid; return 0; }

static char stored_photo[800];
static int photos_stored, photo_fresh;
void spartanportgpu_save_photo_store(const char *path, int fresh) {
    snprintf(stored_photo,sizeof(stored_photo),"%s",path); photo_fresh=fresh; ++photos_stored;
}

static void touch(const char *path, time_t when) {
    FILE *f=fopen(path,"wb"); assert(f); fputs("x",f); fclose(f);
    struct utimbuf times={when,when}; assert(!utime(path,&times));
}

#ifdef _WIN32
#include <windows.h>
static int touch_dir(const char *path, time_t when) {
    HANDLE h=CreateFileA(path,FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,NULL,OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS,NULL);
    if (h==INVALID_HANDLE_VALUE) return -1;
    uint64_t ft=((uint64_t)when+11644473600ULL)*10000000ULL;
    FILETIME filetime={(DWORD)ft,(DWORD)(ft>>32)};
    BOOL ok=SetFileTime(h,NULL,NULL,&filetime);
    CloseHandle(h);
    return ok ? 0 : -1;
}
#else
static int touch_dir(const char *path, time_t when) {
    struct utimbuf times={when,when}; return utime(path,&times);
}
#endif

/* A story save: its parts, of which only Kratos' block and the story's are read. */
static void write_story(const char *name, int level, uint32_t played, uint32_t owned, unsigned char health, int64_t when) {
    char base[600], path[800];
    root(1,NULL,base,sizeof(base));
    snprintf(path,sizeof(path),"%s/%s",base,name); assert(!make_dirs(path));
    snprintf(path,sizeof(path),"%s/%s/SAVEDATA",base,name);
    FILE *f=fopen(path,"wb"); assert(f);
    const int32_t magic=SPARTAN_SAVE_MAGIC; fwrite(&magic,4,1,f);
    for (int part=0;part<14;++part) {
        unsigned char bytes[0x200]={0};
        const uint16_t size=part==3 ? 0xb0 : part==9 ? 24 : (uint16_t)(part*7);
        if (part==3) { memcpy(bytes+0x54,&owned,4); bytes[0x8e]=health; }
        if (part==9) { memcpy(bytes,&played,4); bytes[6]=(unsigned char)level; }
        fwrite(&size,2,1,f); fwrite(bytes,size,1,f);
    }
    fclose(f);
    Param param={.mtime=when};
    snprintf(path,sizeof(path),"%s/%s.sce_sys",base,name); assert(!make_dirs(path));
    snprintf(path,sizeof(path),"%s/%s.sce_sys/param.bin",base,name);
    f=fopen(path,"wb"); assert(f); fwrite(&param,sizeof(param),1,f); fclose(f);
}

/* What the game gets for its list of 34 names (USERDATA, AUTOSAVE and 31 manual saves: one fewer than
 * hides its "New save"), and what the save screen reads from the folder, for `count` manual saves. */
static void check_many(int count) {
    char title[16], base[600], path[800], (*manual)[32]=NULL;
    snprintf(title,sizeof(title),"MANY%d",count);
    runtime_savedata_configure(title);
    root(1,NULL,base,sizeof(base));
    if (count) { /* zero: the folder does not exist yet */
        const char *others[]={"AUTOSAVE","USERDATA","Backup","SD-..x","SD-a-name-of-more-than-31-characters",".SD-hidden"};
        for (size_t i=0;i<sizeof(others)/sizeof(*others);++i) {
            snprintf(path,sizeof(path),"%s/%s",base,others[i]); assert(!make_dirs(path));
        }
        for (int i=0;i<count;++i) {
            snprintf(path,sizeof(path),"%s/SD-%012d",base,i); assert(!make_dirs(path));
            snprintf(path,sizeof(path),"%s/SD-%012d.sce_sys",base,i); assert(!make_dirs(path));
        }
        snprintf(path,sizeof(path),"%s/SD-999999999999",base); touch(path,T(1)); /* a file is no save */
    }
    struct { char before[64]; DirName names[34]; char after[64]; } guest;
    memset(&guest,0xA5,sizeof(guest));
    SearchCond cond={.user=1,.order=1};
    SearchResult found={.names=guest.names,.names_capacity=34};
    assert(save_search(&cond,&found)==0);
    const uint32_t manuals=(uint32_t)(count<31 ? count : 31), expected=manuals+(count ? 2 : 0);
    assert(found.hits==expected && found.set_count==expected);
    for (size_t i=0;i<sizeof(guest.before);++i) assert((unsigned char)guest.before[i]==0xA5 && (unsigned char)guest.after[i]==0xA5);
    for (size_t i=expected*32;i<sizeof(guest.names);++i) assert(((unsigned char *)guest.names)[i]==0xA5);
    if (count) {
        assert(!strcmp(guest.names[0].data,"USERDATA") && !strcmp(guest.names[expected-1].data,"AUTOSAVE"));
        for (uint32_t i=0;i<manuals;++i) { /* the newest names, newest first */
            char want[32]; snprintf(want,sizeof(want),"SD-%012d",count-1-(int)i);
            assert(!strcmp(guest.names[1+i].data,want));
        }
        /* A smaller buffer keeps the two fixed saves. */
        memset(&guest,0xA5,sizeof(guest));
        found.names_capacity=2;
        assert(save_search(&cond,&found)==0 && found.set_count==2 && !strcmp(guest.names[1].data,"AUTOSAVE"));
        assert((unsigned char)guest.names[2].data[0]==0xA5);
        /* A search for a name is answered whole. */
        DirName pattern={"SD-%"};
        cond.dir=&pattern; found.names=NULL; found.names_capacity=0;
        assert(save_search(&cond,&found)==0 && found.hits>=(uint32_t)count && !found.set_count);
    }
    assert(runtime_savedata_manuals(1,&manual)==count && manual);
    for (int i=0;i<count;++i) assert(!strncmp(manual[i],"SD-",3) && strlen(manual[i])==15 && strcmp(manual[i],"SD-999999999999"));
    free(manual);
}

int main(void) {
    const char *tmp=getenv("TMP");
    if (!tmp) tmp=getenv("TEMP");
    if (!tmp) tmp="/tmp";
    snprintf(user_dir,sizeof(user_dir),"%s/spartanport-savedata-test-%d",tmp,(int)getpid());
    runtime_savedata_configure("CUSA01623");
    assert(runtime_savedata_mtime(1,"AUTOSAVE")==0); /* no saves yet */

    assert(save_initialize(NULL)==0);
    DirName autosave={"AUTOSAVE"}, manual={"SAVE0001"};
    MountResult result;
    assert(mount(1,NULL,&autosave,MODE_CREATE2,&result)==0 && save_umount(&result.point)==0);
    assert(mount(1,NULL,&manual,MODE_CREATE2,&result)==0 && save_umount(&result.point)==0);

    /* A save's time is the newest of its files and its param.bin, whatever the folder's own time. */
    char base[600], path[800];
    root(1,NULL,base,sizeof(base));
    snprintf(path,sizeof(path),"%s/AUTOSAVE.sce_sys/param.bin",base); touch(path,T(1000));
    snprintf(path,sizeof(path),"%s/SAVE0001.sce_sys/param.bin",base); touch(path,T(1500));
    snprintf(path,sizeof(path),"%s/SAVE0001",base); assert(!touch_dir(path,T(1000)));
    snprintf(path,sizeof(path),"%s/AUTOSAVE/data.bin",base); touch(path,T(2000));
    snprintf(path,sizeof(path),"%s/AUTOSAVE",base); assert(!touch_dir(path,T(1000)));
    assert(runtime_savedata_mtime(1,"AUTOSAVE")==T(2000) && runtime_savedata_mtime(1,"SAVE0001")==T(1500));
    assert(runtime_savedata_mtime(1,"MISSING")==0 && runtime_savedata_mtime(1,"../x")==0);

    /* A directory touched with a newer timestamp must NOT override the files inside. */
    snprintf(path,sizeof(path),"%s/SAVE0001",base); assert(!touch_dir(path,T(5000)));
    assert(runtime_savedata_mtime(1,"SAVE0001")==T(1500));

    /* An empty save directory without any files or param.bin returns 0 even if directory mtime > 0. */
    snprintf(path,sizeof(path),"%s/SAVEEMPTY",base);
    assert(!make_dirs(path));
    assert(!touch_dir(path,T(3000)));
    assert(runtime_savedata_mtime(1,"SAVEEMPTY")==0);

    /* Writing a save's picture stores the place's photo beside it; the autosave takes its own. */
    char photo[800];
    const Icon icon={"png",3,3,{0}};
    DirName userdata={"USERDATA"};
    assert(mount(1,NULL,&manual,MODE_CREATE2,&result)==0 && save_icon(&result.point,&icon)==0);
    assert(!runtime_savedata_photo(1,"SAVE0001",photo,sizeof(photo)) && !strcmp(photo,stored_photo));
    assert(photos_stored==1 && !photo_fresh && save_umount(&result.point)==0);
    assert(mount(1,NULL,&autosave,MODE_CREATE2,&result)==0 && save_icon(&result.point,&icon)==0);
    assert(photos_stored==2 && photo_fresh && save_umount(&result.point)==0);
    assert(mount(1,NULL,&userdata,MODE_CREATE2,&result)==0 && save_icon(&result.point,&icon)==0);
    assert(photos_stored==2 && save_umount(&result.point)==0);
    assert(runtime_savedata_photo(1,"../x",photo,sizeof(photo))==-1);

    /* The last story: its difficulty only, the newest played through, and one just begun is not it. */
    unsigned char player[0xb0]; char name[64];
    assert(!runtime_savedata_last_story(0,player,name,sizeof(name)));
    write_story("SD-1",0,900,1,1,T(5));
    write_story("SD-2",0,100,1,2,T(9));
    assert(runtime_savedata_last_story(0,player,name,sizeof(name)) && !strcmp(name,"SD-1"));
    write_story("SD-3",0,700,8,3,T(6));
    write_story("SD-4",0,600,8,4,T(7));
    write_story("SD-5",1,900,8,5,T(8));
    assert(runtime_savedata_last_story(0,player,name,sizeof(name)) && !strcmp(name,"SD-4") && player[0x8e]==4);
    assert(runtime_savedata_last_story(1,player,name,sizeof(name)) && !strcmp(name,"SD-5"));
    assert(!runtime_savedata_last_story(2,player,name,sizeof(name)));

#ifndef _WIN32
    /* Symlinks pointing outside the save directory are not followed. */
    snprintf(path,sizeof(path),"%s/external.bin",user_dir); touch(path,T(99999));
    char link_path[800]; snprintf(link_path,sizeof(link_path),"%s/SAVE0001/symlink.bin",base);
    assert(!symlink(path,link_path));
    assert(runtime_savedata_mtime(1,"SAVE0001")==T(1500));
    assert(!unlink(link_path));
#endif

    const int counts[]={0,1,30,31,32,33,34,512,513};
    for (size_t i=0;i<sizeof(counts)/sizeof(*counts);++i) check_many(counts[i]);

    remove_tree(user_dir);
    puts("savedata test: ok");
    return 0;
}
