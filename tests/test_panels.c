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
    /* shared scroll model (the Chat card stack's state) */
    {
        PanelsScroll s; panels_scroll_init(&s);
        CHECK(s.offset==0.0f && s.total==0.0f);
        CHECK(panels_scroll_max(100.0f,100.0f)==0.0f);
        CHECK(panels_scroll_max(250.0f,100.0f)==150.0f);
        CHECK(panels_scroll_max(50.0f,100.0f)==0.0f);
        /* content that fits: no scroll, always at bottom */
        panels_scroll_set_total(&s,80.0f);
        panels_scroll_wheel_steps(&s,3.0f,100.0f);
        CHECK(s.offset==0.0f && panels_scroll_at_bottom(&s)==1);
        /* overflow: wheel up moves toward older, clamped at max */
        panels_scroll_set_total(&s,1000.0f);
        panels_scroll_wheel_steps(&s,1.0f,200.0f);
        CHECK(s.offset==54.0f);
        panels_scroll_wheel_steps(&s,100.0f,200.0f);
        CHECK(s.offset==800.0f); /* max = 1000-200 */
        /* wheel down returns to the tail and stops there */
        panels_scroll_wheel_steps(&s,-100.0f,200.0f);
        CHECK(s.offset==0.0f && panels_scroll_at_bottom(&s)==1);
        /* growth while following: stays pinned to the tail */
        panels_scroll_set_total(&s,1200.0f);
        CHECK(s.offset==0.0f && s.total==1200.0f);
        /* growth while scrolled up: the view does not move */
        panels_scroll_by(&s,300.0f,200.0f);
        CHECK(s.offset==300.0f);
        panels_scroll_set_total(&s,1500.0f); /* +300 of new cards */
        CHECK(s.offset==600.0f);
        panels_scroll_clamp(&s,200.0f);
        CHECK(s.offset==600.0f); /* max is now 1300: untouched */
        /* shrink (session load): offset shifts down with content */
        panels_scroll_set_total(&s,900.0f);
        CHECK(s.offset==0.0f); /* 600-600, clamped at the tail */
        /* page moves: up a viewport, down a viewport */
        panels_scroll_set_total(&s,2000.0f);
        panels_scroll_page(&s,1,200.0f);
        CHECK(s.offset==160.0f); /* 200-40 overlap */
        panels_scroll_page(&s,-1,200.0f);
        CHECK(s.offset==0.0f);
        panels_scroll_to_top(&s,200.0f);
        CHECK(s.offset==1800.0f);
        panels_scroll_to_bottom(&s);
        CHECK(s.offset==0.0f);
        /* thumb geometry: bottom -> track bottom, top -> track top */
        float ty=0.0f, th=0.0f;
        panels_scroll_set_total(&s,1000.0f);
        panels_scroll_thumb(&s,200.0f,10.0f,400.0f,&ty,&th);
        CHECK(th>23.9f && th<80.1f); /* 400*200/1000 = 80 */
        CHECK(ty+th>409.9f && ty+th<410.1f); /* pinned at bottom */
        panels_scroll_to_top(&s,200.0f);
        panels_scroll_thumb(&s,200.0f,10.0f,400.0f,&ty,&th);
        CHECK(ty>9.9f && ty<10.1f); /* at the track top */
        /* drag inverse round-trips at both ends and the middle */
        CHECK(panels_scroll_offset_for_thumb_y(&s,200.0f,10.0f,400.0f,10.0f)==800.0f);
        float mid_y=0.0f, mid_h=0.0f;
        s.offset=400.0f;
        panels_scroll_thumb(&s,200.0f,10.0f,400.0f,&mid_y,&mid_h);
        float back=panels_scroll_offset_for_thumb_y(&s,200.0f,10.0f,400.0f,mid_y);
        CHECK(back>399.0f && back<401.0f);
        /* tiny content: the thumb fills the track */
        panels_scroll_set_total(&s,50.0f);
        panels_scroll_thumb(&s,200.0f,10.0f,400.0f,&ty,&th);
        CHECK(th==400.0f && ty==10.0f);
    }
    /* the rail's TOOLS list (Defect 3): a top-anchored list on
     * the same model. 30 tools at the rail's 28 px row pitch in
     * a 280 px viewport: the home position (offset at max) shows
     * the first rows, the tail position shows the last, and the
     * wheel walks the window between them. */
    {
        PanelsScroll r; panels_scroll_init(&r);
        panels_scroll_set_total(&r,30.0f*28.0f); /* 840 */
        /* home: first tool at the top */
        r.offset=panels_scroll_max(r.total,280.0f);
        CHECK(panels_scroll_max(r.total,280.0f)==560.0f);
        CHECK(panels_scroll_top_shift(&r,280.0f)==0.0f);
        /* at home the first row shows and the 30th is off-screen */
        CHECK(panels_scroll_row_visible(0.0f,26.0f,0.0f,280.0f)==1);
        CHECK(panels_scroll_row_visible(29.0f*28.0f,26.0f,0.0f,280.0f)==0);
        /* one wheel notch up (toward older = toward the top of
         * the list) is already home: clamped, no movement */
        panels_scroll_wheel_steps(&r,1.0f,280.0f);
        CHECK(r.offset==560.0f);
        /* wheel down walks toward the tail 54 px a notch */
        panels_scroll_wheel_steps(&r,-1.0f,280.0f);
        CHECK(r.offset==506.0f);
        CHECK(panels_scroll_top_shift(&r,280.0f)==54.0f);
        /* the tail: the last row's bottom meets the viewport's */
        panels_scroll_wheel_steps(&r,-100.0f,280.0f);
        CHECK(r.offset==0.0f);
        CHECK(panels_scroll_top_shift(&r,280.0f)==560.0f);
        CHECK(840.0f-panels_scroll_top_shift(&r,280.0f)==280.0f);
        /* at the tail the 30th row shows and the first is gone */
        CHECK(panels_scroll_row_visible(29.0f*28.0f-560.0f,26.0f,0.0f,280.0f)==1);
        CHECK(panels_scroll_row_visible(-560.0f,26.0f,0.0f,280.0f)==0);
        /* a list that fits does not scroll */
        panels_scroll_set_total(&r,200.0f);
        CHECK(panels_scroll_top_shift(&r,280.0f)==0.0f);
        CHECK(panels_scroll_top_shift(NULL,280.0f)==0.0f);
        /* row visibility: the live-rect rule */
        CHECK(panels_scroll_row_visible(100.0f,26.0f,100.0f,280.0f)==1);
        CHECK(panels_scroll_row_visible(80.0f,26.0f,100.0f,280.0f)==1);
        CHECK(panels_scroll_row_visible(74.0f,26.0f,100.0f,280.0f)==0);
        CHECK(panels_scroll_row_visible(370.0f,26.0f,100.0f,280.0f)==1);
        CHECK(panels_scroll_row_visible(380.0f,26.0f,100.0f,280.0f)==0);
        CHECK(panels_scroll_row_visible(500.0f,26.0f,100.0f,280.0f)==0);
    }
    /* ---------- the task log: parse, fold, load ---------- */
    {
        const char *path = "/tmp/tether-panels-task.jsonl";
        const char *log =
            "{\"ts\":\"2026-12-16T07:00:00Z\",\"event\":\"created\","
            "\"state\":\"open\",\"driver\":\"echoer\","
            "\"origin\":\"stdio\",\"brief\":\"Echo this\\nbrief\"}\n"
            "{\"ts\":\"2026-12-16T07:00:01Z\",\"event\":\"state\","
            "\"state\":\"working\",\"note\":\"dispatched\"}\n"
            "{\"ts\":\"2026-12-16T07:00:02Z\",\"event\":\"message\","
            "\"role\":\"answer\",\"label\":\"echoer\","
            "\"text\":\"Echo this\"}\n"
            "{\"ts\":\"2026-12-16T07:00:03Z\",\"event\":\"state\","
            "\"state\":\"answered\",\"note\":\"\"}\n"
            "{\"ts\":\"2026-12-16T07:00:04Z\",\"event\":\"attachment\","
            "\"name\":\"notes.md\",\"bytes\":42}\n"
            "{\"ts\":\"2026-12-16T07:00:05Z\",\"event\":\"note\","
            "\"text\":\"a note\"}\n"
            "{\"ts\":\"2026-12-16T07:00:06Z\",\"event\":\"crea"; /* torn */
        write_file(path, log, strlen(log));

        PanelsTaskEvent ev;
        CHECK(panels_task_parse_line(
                  "{\"ts\":\"t\",\"event\":\"message\",\"role\":"
                  "\"followup\",\"label\":\"app\",\"text\":\"hi\"}",
                  &ev) == 1);
        CHECK(strcmp(ev.kind, "message") == 0 &&
              strcmp(ev.label, "followup app") == 0 &&
              strcmp(ev.text, "hi") == 0);
        CHECK(panels_task_parse_line("not json", &ev) == 0);
        CHECK(panels_task_parse_line("{\"no\":\"event\"}", &ev) == 0);
        CHECK(panels_task_parse_line(NULL, &ev) == 0);

        PanelsTaskSummary s;
        CHECK(panels_task_summarize_file(path, "T-0007", &s) == 1);
        CHECK(strcmp(s.code, "T-0007") == 0);
        CHECK(strcmp(s.state, "answered") == 0);
        CHECK(strcmp(s.driver, "echoer") == 0);
        CHECK(strcmp(s.brief, "Echo this") == 0); /* first line only */
        CHECK(strcmp(s.updated, "2026-12-16T07:00:05Z") == 0);
        CHECK(s.attachments == 1);

        PanelsTaskEvent evs[16];
        int n = panels_task_load_file(path, evs, 16);
        CHECK(n == 6); /* the torn line is not an event */
        CHECK(n == 6 && strcmp(evs[0].kind, "created") == 0 &&
              strcmp(evs[2].label, "answer echoer") == 0 &&
              strcmp(evs[3].kind, "state") == 0 &&
              strcmp(evs[3].label, "answered") == 0 &&
              strcmp(evs[4].kind, "attachment") == 0 &&
              strcmp(evs[4].text, "42 bytes") == 0 &&
              strcmp(evs[5].kind, "note") == 0);

        PanelsTaskSummary none;
        CHECK(panels_task_summarize_file(
                  "/tmp/tether-panels-no-such.jsonl", "T-0001",
                  &none) == 0);
        CHECK(panels_task_load_file("/tmp/tether-panels-no-such.jsonl",
                                    evs, 16) == 0);
    }
    printf("panels tests: %d checks, %d failures\n",checks,fails);
    return fails?1:0;
}
