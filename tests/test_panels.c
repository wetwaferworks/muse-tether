#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "panels.h"
#include "session.h"
#include "../server/core.h"

/* --- stubs for the modules panels.c links against --- */
int mt_config_get(const char *k, char *o, size_t n){(void)k; if(n)o[0]='\0'; return 0;}
int mt_session_list(MtSessionInfo *o, int m){(void)o;(void)m; return 0;}
void tether_data_dir(char *o, size_t n){ snprintf(o,n,"/tmp"); }
struct MtDraw { int dummy; };
MtDraw *mt_draw_create(void *w){(void)w; return NULL;}
void mt_draw_destroy(MtDraw *d){(void)d;}
void mt_draw_resize(MtDraw *d, unsigned a, unsigned b){(void)d;(void)a;(void)b;}
void mt_draw_begin(MtDraw *d){(void)d;}
void mt_draw_end(MtDraw *d){(void)d;}
void mt_draw_clip_begin(MtDraw *d,float a,float b,float c,float e){(void)d;(void)a;(void)b;(void)c;(void)e;}
void mt_draw_clip_end(MtDraw *d){(void)d;}
void mt_draw_clear(MtDraw *d, MtColor c){(void)d;(void)c;}
void mt_draw_fill_rect(MtDraw *d,float a,float b,float c,float e,MtColor f){(void)d;(void)a;(void)b;(void)c;(void)e;(void)f;}
void mt_draw_fill_round_rect(MtDraw *d,float a,float b,float c,float e,float r,MtColor f){(void)d;(void)a;(void)b;(void)c;(void)e;(void)r;(void)f;}
void mt_draw_stroke_round_rect(MtDraw *d,float a,float b,float c,float e,float r,MtColor f,float w){(void)d;(void)a;(void)b;(void)c;(void)e;(void)r;(void)f;(void)w;}
void mt_draw_line(MtDraw *d,float a,float b,float c,float e,MtColor f,float w){(void)d;(void)a;(void)b;(void)c;(void)e;(void)f;(void)w;}
void mt_draw_text(MtDraw *d,const char *t,float a,float b,float c,float e,float s,MtColor f,int bo){(void)d;(void)t;(void)a;(void)b;(void)c;(void)e;(void)s;(void)f;(void)bo;}
float mt_measure_text(MtDraw *d,const char *t,float w,float s,int b){(void)d;(void)t;(void)w;(void)s;(void)b; return 14.0f;}

static int checks=0, fails=0;
#define CHECK(cond) do{ checks++; if(!(cond)){ fails++; printf("FAIL %s:%d %s\n",__FILE__,__LINE__,#cond);} }while(0)

static void write_file(const char *path, const void *data, size_t n){
    FILE *f=fopen(path,"wb"); fwrite(data,1,n,f); fclose(f);
}

int main(void){
    PanelsJournalEntry e;
    /* parse: full tether line */
    CHECK(panels_parse_journal_line("2026-12-13T10:00:00Z\tshell_exec\tls -la\texit 0: ok\n","tether",&e)==1);
    CHECK(strcmp(e.ts,"2026-12-13T10:00:00Z")==0);
    CHECK(strcmp(e.tool,"shell_exec")==0);
    CHECK(strcmp(e.args,"ls -la")==0);
    CHECK(strcmp(e.result,"exit 0: ok")==0);
    /* parse: 3-field app line */
    CHECK(panels_parse_journal_line("2026-12-13T10:01:00Z\tupdate\tupdate check requested\n","app",&e)==1);
    CHECK(strcmp(e.tool,"update")==0);
    CHECK(strcmp(e.args,"update check requested")==0);
    CHECK(e.result[0]=='\0');
    /* parse: unstructured + empty */
    CHECK(panels_parse_journal_line("just some text\n","app",&e)==1);
    CHECK(e.ts[0]=='\0' && strcmp(e.args,"just some text")==0);
    CHECK(panels_parse_journal_line("  \n","app",&e)==0);
    CHECK(panels_parse_journal_line(NULL,"app",&e)==0);
    /* activity */
    panels_parse_journal_line("2026-12-13T10:00:00Z\tshell_exec\tls\tok","tether",&e);
    CHECK(panels_journal_entry_is_activity(&e)==1);
    panels_parse_journal_line("2026-12-13T10:00:00Z\tserver\tstart\tlistening","tether",&e);
    CHECK(panels_journal_entry_is_activity(&e)==0);
    panels_parse_journal_line("2026-12-13T10:00:00Z\tupdate\tx","app",&e);
    CHECK(panels_journal_entry_is_activity(&e)==0);
    /* refusal */
    panels_parse_journal_line("2026-12-13T10:00:00Z\tshell_exec\trm x\tRefused: recorded in permission-requests.log","tether",&e);
    CHECK(panels_journal_entry_is_refusal(&e)==1);
    panels_parse_journal_line("2026-12-13T10:00:00Z\tbogus\t{}\terror: unknown tool","tether",&e);
    CHECK(panels_journal_entry_is_refusal(&e)==1);
    panels_parse_journal_line("2026-12-13T10:00:00Z\tshell_exec\tls\texit 0: fine","tether",&e);
    CHECK(panels_journal_entry_is_refusal(&e)==0);
    /* binary classification */
    const unsigned char bin[]={'a',0,'b'};
    CHECK(panels_text_is_binary(bin,sizeof bin)==1);
    CHECK(panels_text_is_binary((const unsigned char*)"plain text",10)==0);
    CHECK(panels_text_is_binary((const unsigned char*)"",0)==0);
    /* bounded text read */
    char buf[PANELS_FILE_MAX_BYTES+1]; long sz=-2;
    write_file("/tmp/panels-test/t.txt","hello\nworld\n",12);
    CHECK(panels_read_text_file("/tmp/panels-test/t.txt",buf,sizeof buf,&sz)==PANELS_FILE_OK);
    CHECK(strcmp(buf,"hello\nworld\n")==0 && sz==12);
    write_file("/tmp/panels-test/b.bin",bin,sizeof bin);
    CHECK(panels_read_text_file("/tmp/panels-test/b.bin",buf,sizeof buf,&sz)==PANELS_FILE_BINARY);
    FILE *big=fopen("/tmp/panels-test/big.txt","wb");
    for(int i=0;i<PANELS_FILE_MAX_BYTES+1;i++) fputc('x',big);
    fclose(big);
    CHECK(panels_read_text_file("/tmp/panels-test/big.txt",buf,sizeof buf,&sz)==PANELS_FILE_TOO_LARGE);
    CHECK(sz==PANELS_FILE_MAX_BYTES+1);
    CHECK(panels_read_text_file("/tmp/panels-test/nope.txt",buf,sizeof buf,&sz)==PANELS_FILE_UNREADABLE);
    /* journal file load */
    write_file("/tmp/panels-test/j.log",
      "2026-12-13T10:00:00Z\tshell_exec\tls\tok\n"
      "2026-12-13T10:02:00Z\tmachine_status\t{}\tup\n"
      "\n"
      "2026-12-13T10:03:00Z\trepo_status\t{}\tok\n", 150);
    /* note: byte count above is padded; rewrite exactly */
    FILE *jf=fopen("/tmp/panels-test/j.log","wb");
    fputs("2026-12-13T10:00:00Z\tshell_exec\tls\tok\n",jf);
    fputs("2026-12-13T10:02:00Z\tmachine_status\t{}\tup\n",jf);
    fputs("\n",jf);
    fputs("2026-12-13T10:03:00Z\trepo_status\t{}\tok\n",jf);
    fclose(jf);
    PanelsJournalEntry arr[8];
    int n=panels_journal_load_file("/tmp/panels-test/j.log","tether",arr,8);
    CHECK(n==3);
    CHECK(strcmp(arr[1].tool,"machine_status")==0);
    CHECK(panels_journal_load_file("/tmp/panels-test/missing.log","tether",arr,8)==0);
    printf("panels tests: %d checks, %d failures\n",checks,fails);
    return fails?1:0;
}
