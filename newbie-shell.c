/*
 * newbie-shell — an interactive Unix practice shell.
 * cc -std=c99 -O2 newbie-shell.c -o newbie-shell
 * The exercise volume and its terminal recording live entirely in memory.
 */
/* Native BSD headers expose SIGWINCH and OSS types in the default namespace. */
#if !defined(__FreeBSD__) && !defined(__OpenBSD__) && !defined(__NetBSD__) && !defined(__DragonFly__)
#define _XOPEN_SOURCE 700
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE 1
#endif
#include <ctype.h>
#include <errno.h>
#include <pwd.h>
#include <grp.h>
#include <limits.h>
#include <langinfo.h>
#include <locale.h>
#include <poll.h>
#include <regex.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

static int term_glyph(const char *s, size_t len, int *cols)
{
    *cols = 1;
    if (!len || (unsigned char)*s < 32 || (unsigned char)*s == 127) return -1;
    if ((unsigned char)*s < 127) return 1;
    mbstate_t state = {0};
    wchar_t wc;
    size_t n = mbrtowc(&wc, s, len, &state);
    if (n == (size_t)-1 || n == (size_t)-2 || !n) return -1;
    int width = wcwidth(wc);
    if (width < 0) return -1;
    *cols = width;
    return (int)n;
}

static struct termios original;
static int terminal_active, alt_screen, color;
static volatile sig_atomic_t stopping, resizing, suspending;

static int ui_english;
static int final_input;
static void final_tracking(int on);
static void shell_mark(char mark);
static int pager_active, apple_terminal, audible;
static void pager_tracking(int on);
static void manual_open(int chapter);
static void pager_open(const char *path, const char *text);
static int experience(void);
static int agitation(int kind);
static void margin_echo(const char *line, int column, int strength);
static const char *last_ink(void);
static int ed_cells(const char *s, size_t n);
static void interrupt_echo(const char *reason);
static void final_reader(const char *reason, unsigned field, size_t bytes_written);
static void restore_window(void);
static void window_tick(void);
static void publish_directory(int previous);
static void restore_directory(void);
static void resume_directory(void);
static int retry_tick(int wait);

/* A single interrupted transmission. A later fault may lengthen it, but a
   slow terminal never accumulates a backlog of overdue beeps. */
static struct {
    int beat, count, row, column;
    unsigned jitter;
    int64_t due, ready;
    char text[64];
} retry_line;

static void catch_signal(int sig)
{
    if (sig == SIGWINCH) resizing = 1;
    else if (sig == SIGTSTP) suspending = 1;
    else stopping = sig;
}

static int listen_for(int sig, void (*handler)(int))
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_handler = handler;
    sigemptyset(&action.sa_mask);
    return sigaction(sig, &action, NULL);
}

static int enter_terminal(void)
{
    struct termios t = original;
    t.c_lflag &= ~(ICANON | ECHO | IEXTEN | ISIG);
    t.c_iflag &= ~(IXON | IXOFF | ICRNL);
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &t) < 0) return 0;
    terminal_active = 1;
    fputs("\033[?2004h", stdout);
    return 1;
}

static void switch_screen(int alternate)
{
    if (alternate == alt_screen) return;
    retry_line.count = 0;
    fputs(alternate ? "\033[?1049h\033[?25l" : "\033(B\033[0m\033[?25h\033[?1049l", stdout);
    alt_screen = alternate;
}

static void leave_terminal(void)
{
    if (!terminal_active) return;
    retry_line.count = 0;
    if (final_input) final_tracking(0);
    if (pager_active) pager_tracking(0);
    restore_window();
    restore_directory();
    switch_screen(0);
    fputs("\033[0m\033[?2004l", stdout);
    fflush(stdout);
    /* Input sent to the departing virtual shell belongs to this process. */
    while (tcsetattr(STDIN_FILENO, TCSAFLUSH, &original) < 0 && errno == EINTR) {}
    terminal_active = 0;
}

static struct winsize dimensions(void)
{
    struct winsize w = {0};
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &w);
    if (!w.ws_col) w.ws_col = 80;
    if (!w.ws_row) w.ws_row = 24;
    return w;
}

static int screen_cols(void) { return dimensions().ws_col; }

static int64_t monotonic_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Each aperture opens along a retained scan line. The hardware cursor is the
   pupil; vein branches and interference use the bytes of the last command. */
enum { GLASS_W = 144, GLASS_H = 48, GLASS_N = GLASS_W * GLASS_H };
static unsigned char glass[GLASS_N];
enum { GLASS_SHADE = 16, GLASS_STONE, GLASS_PEARL, GLASS_VEIL,
       GLASS_CAPILLARY, GLASS_WET, GLASS_CLEAR };
static const unsigned char phosphors[][3] = {
    {10,11,15},{27,22,29},{56,34,41},{91,44,52},{132,60,67},{166,99,99},
    {191,135,125},{221,190,164},{222,215,190},{238,233,212},{117,142,125},
    {75,107,103},{48,75,77},{24,41,46},{115,77,83},{166,158,139},
    {149,133,132},{181,172,153},{202,195,173},{165,129,126},{188,151,143},
    {135,139,126},{0,0,0}
};
static const int ink256[] = {
    232,234,235,52,95,131,174,181,187,230,108,66,23,234,95,144,
    102,145,187,138,181,102
};
static uint32_t entropy, glass_id;
static int glass_sent;
enum frontend { FE_ANSI, FE_APPLE, FE_VTE, FE_KITTY, FE_ITERM, FE_CONTOUR, FE_XTERM };
static enum frontend frontend;
static int direct_rgb;
static int glyph_tier;
static uint32_t overprint_marks[6];
static size_t overprint_count;
static void sc_put_rune(uint32_t cp);

static int utf8_locale(void)
{
    const char *codeset = nl_langinfo(CODESET);
    return !strcasecmp(codeset,"UTF-8") || !strcasecmp(codeset,"UTF8");
}

static int glyph_fits(uint32_t cp, int cells)
{
    char bytes[MB_LEN_MAX];
    mbstate_t state = {0};
    return wcwidth((wchar_t)cp) == cells &&
           wcrtomb(bytes,(wchar_t)cp,&state) != (size_t)-1;
}

/* Terminal identity and LC_CTYPE tell us which repertoire to try. Neither
   reports the local font or the fonts installed at the far end of an SSH tty. */
static int select_glyphs(int declared_utf8)
{
    const char *setting = getenv("NEWBIE_SHELL_GLYPHS");
    const char *term = getenv("TERM");
    if (!setting || !*setting || !strcmp(setting,"auto")) {
        int text_console = !term || !strcmp(term,"linux") || !strncmp(term,"vt",2) || !strcmp(term,"ansi");
        glyph_tier = declared_utf8 && !text_console;
        if (glyph_tier && (frontend == FE_KITTY || frontend == FE_ITERM ||
            frontend == FE_VTE || frontend == FE_CONTOUR)) glyph_tier = 2;
    } else if (!strcmp(setting,"basic")) glyph_tier = 0;
    else if (!strcmp(setting,"utf8")) glyph_tier = 1;
    else if (!strcmp(setting,"extended")) glyph_tier = 2;
    else {
        fputs("newbie-shell: NEWBIE_SHELL_GLYPHS=auto|basic|utf8|extended\n",stderr);
        return 0;
    }
    static const uint32_t marks[] = {0x0332,0x0305,0x0336,0x0324,0x0338,0x031a};
    size_t count = glyph_tier == 2 ? 6 : glyph_tier == 1 ? 3 : 0;
    for (size_t i = 0; i < count; ++i)
        if (glyph_fits(marks[i],0)) overprint_marks[overprint_count++] = marks[i];
    return 1;
}

/* Only mark the glyph that was actually painted. A blank or an existing
   combining suffix cannot anchor a detached overstrike. */
static void overprint(const char *text, size_t n, unsigned phase)
{
    if (!overprint_count || !n) return;
    size_t start = n - 1;
    while (start && ((unsigned char)text[start] & 0xc0) == 0x80) --start;
    int cells;
    if ((unsigned char)text[start] <= ' ' || term_glyph(text+start,n-start,&cells) < 1 || cells <= 0) return;
    size_t mark = ((unsigned char)text[n-1] + phase) % overprint_count;
    sc_put_rune(overprint_marks[mark]);
}

static unsigned draw_lots(unsigned n)
{
    entropy ^= entropy << 13;
    entropy ^= entropy >> 17;
    entropy ^= entropy << 5;
    return entropy % n;
}

static int env_is(const char *key, const char *value)
{
    const char *actual = getenv(key);
    return actual && !strcmp(actual, value);
}

static void identify_frontend(void)
{
    unsigned long seed = (unsigned long)monotonic_ms() ^ (unsigned long)getpid() * 2654435761u;
    entropy = (uint32_t)seed | 1u;
    glass_id = (draw_lots(0x70000000) + 1);
    const char *term = getenv("TERM");
    direct_rgb = env_is("COLORTERM","truecolor") || env_is("COLORTERM","24bit");
    if (getenv("TMUX") || getenv("STY") || (term && (!strncmp(term,"screen",6) || !strncmp(term,"tmux",4)))) return;
    if (apple_terminal) frontend = FE_APPLE;
    else if (env_is("TERM","xterm-kitty") || env_is("TERM_PROGRAM","kitty")) frontend = FE_KITTY;
    else if (env_is("TERM_PROGRAM","iTerm.app")) frontend = FE_ITERM;
    else if (env_is("TERM_PROGRAM","contour") || env_is("TERM","contour")) frontend = FE_CONTOUR;
    else if (getenv("VTE_VERSION") || getenv("GNOME_TERMINAL_SCREEN")) frontend = FE_VTE;
    else if (getenv("XTERM_VERSION") && term && !strncmp(term,"xterm",5)) frontend = FE_XTERM;
}

static void drop_glass(void)
{
    if (glass_sent && frontend == FE_KITTY)
        printf("\033_Ga=d,d=I,i=%u,q=2\033\\", (unsigned)glass_id);
    glass_sent = 0;
}

static void final_tracking(int on)
{
    if (on) {
        fputs("\033[?1004h\033[?1003h\033[?1006h", stdout);
        if (frontend == FE_KITTY) fputs("\033]22;>crosshair\033\\", stdout);
        if (frontend == FE_XTERM) fputs("\033[?30s\033[?30l", stdout);
    } else {
        drop_glass();
        if (frontend == FE_XTERM) fputs("\033[?30r", stdout);
        if (frontend == FE_KITTY) fputs("\033]22;<\033\\", stdout);
        fputs("\033[?1006l\033[?1003l\033[?1004l", stdout);
    }
    fflush(stdout);
}

static unsigned coarse_noise(int x, int y, unsigned seed)
{
    unsigned v = (unsigned)x * 374761393u + (unsigned)y * 668265263u + seed;
    v = (v ^ (v >> 13)) * 1274126177u;
    return v ^ (v >> 16);
}

/* Narrow, branching capillaries run in from each canthus. Use a slower
   spatial frequency for the vessel bed than for its single-pixel branches. */
static int sclera(int dx,int dy,int radius,int top,int floor,unsigned seed,unsigned grain)
{
    int side=abs(dx)*100/radius, q=(dy-top)*100/(floor-top);
    int value=221-36*side*side/10000;
    if(q<49) value-=(49-q)*(49-q)/36;
    if(q>73) value-=(q-73)/2;
    value += (int)(grain%7)-3;
    int base=value<155 ? GLASS_SHADE : value<173 ? 15 : value<189 ? GLASS_STONE :
             value<205 ? GLASS_PEARL : 8;
    if(side<31) return base;
    int d=radius-abs(dx);
    unsigned root=dx<0 ? seed : seed>>8;
    for(int branch=0;branch<2;++branch) {
        unsigned key=root>>(branch*3);
        int run=radius*(33+(int)(key%27))/100;
        if(d>run) continue;
        int direction=branch ? 1 : -1;
        int turn=(d+(int)(key%11))%15;
        int wobble=(turn<8 ? turn : 15-turn)-3;
        int trace=direction*(d*(3+(int)(key%5))/14) + wobble*d/(run+1)/2;
        if(d>run/3 && d<run*3/4 && dy==trace-direction*(d-run/3)/4)
            return GLASS_CAPILLARY;
        if(dy==trace) return side>81 ? 5 : (d<run*2/3 ? GLASS_VEIL : GLASS_CAPILLARY);
        if(side>77 && abs(dy-trace)==1 && (grain&3u)!=0) return GLASS_VEIL;
    }
    return base;
}

static int cornea(int px,int py,int iris,unsigned seed)
{
    int rr=px*px+py*py, ax=abs(px), ay=abs(py);
    if(rr>(iris-2)*(iris-2)) return 13;
    if(px>=-iris/3 && px<-iris/3+2 && py>=-iris/2 && py<-iris/2+2) return 9;
    if(iris>7 && px==iris/3 && py==iris/3) return GLASS_WET;
    if(ax<=iris/4+1 && ay<iris*2/3) return 0;
    /* A fibre keeps its angular phase from the pupil to the limbal ring. */
    int ray=ax>ay ? 12*ay/ax : 24-12*ax/(ay?ay:1);
    unsigned fibre=coarse_noise(ray,(px<0)*2+(py<0),seed);
    if(rr<(iris/2+1)*(iris/2+1)) return (fibre&3u) ? 12 : 11;
    return (fibre%6)<2 ? 10 : ((fibre%6)<5 ? 11 : 12);
}

static void aperture(int cx,int cy,int radius,int height,int gaze,int vertical,
                     unsigned seed,int exposed)
{
    for(int y=0;y<GLASS_H;++y) for(int x=0;x<GLASS_W;++x) {
        int dx=x-cx;
        /* A torn strip carries a few pixels of the right lid out of register. */
        if(exposed && y==cy-height/3 && dx>radius/3) dx-=3+(int)(seed%5);
        if(abs(dx)>=radius) continue;
        int arch=height*(radius*radius-dx*dx)/(radius*radius);
        int dy=y-cy+dx/(radius/3+1), top=-arch, floor=arch*3/4;
        unsigned grain=coarse_noise(x,y,seed);
        int pigment=GLASS_CLEAR;
        if(dy<top-2 || dy>floor+3) {
            if(exposed && dy==top-4 && (dx+radius)/7%3==1) pigment=3;
            if(exposed && dy==floor+5 && dx>radius/5 && dx<radius*3/5) pigment=14;
        } else if(dy<=top) {
            pigment=dy==top ? 3 : (dy==top-1 && dx<radius/3 ? 5 : 2);
            if(exposed && dy==top-1 && (dx+radius+(int)(seed%7))%19<4) continue;
        } else if(dy>=floor) {
            int band=dy-floor;
            pigment=band==0 ? GLASS_WET : band==1 ? 5 : (band==2 ? 3 : 2);
            if(band==0 && ((dx>-radius*2/3 && dx<-radius/3) ||
                           (dx>radius/5 && dx<radius/3))) pigment=7;
            if(band==0 && dx==-radius/2) pigment=9;
            if(band==1 && dx>radius/3 && dx<radius/2 && grain%4!=0) pigment=6;
        } else {
            int px=dx-gaze, py=dy-vertical, iris=height*3/4+1;
            if(px*px+py*py<=iris*iris) pigment=cornea(px,py,iris,seed);
            else pigment=sclera(dx,dy,radius,top,floor,seed,grain);
            if(abs(dx)>radius-5) pigment=(grain&3u) ? 5 : GLASS_VEIL;
        }
        if(pigment!=GLASS_CLEAR) glass[y*GLASS_W+x]=(unsigned char)pigment;
    }
}

static void develop_glass(const char *word, int stage, int focus_x, int focus_y, int blink)
{
    unsigned seed = 2166136261u;
    for (const unsigned char *p=(const unsigned char *)word; *p; ++p) seed=(seed^*p)*16777619u;
    memset(glass,GLASS_CLEAR,sizeof glass);
    int lid = stage==1 ? 4 : stage==2 ? 11 : 17;
    if (blink) lid = lid/3+1;
    aperture(68,23,stage==1 ? 34 : 50,lid,focus_x*lid/135,focus_y*lid/280,seed,stage>=3);
    if (stage>=2) aperture(139,8,27,blink?2:8,focus_x/22,focus_y/40,seed+21,1);
    if (stage>=3) {
        aperture(10,38,27,blink?3:9,focus_x/20,focus_y/42,seed+43,1);
        aperture(123,44,21,6,-focus_x/32,focus_y/50,seed+89,1);
    }
}

/* One tiny indexed PNG: a single uncompressed DEFLATE block. The same
   palette and pixels drive cell, sixel and inline image representations. */
static void store_u32(unsigned char *dst, uint32_t x)
{
    dst[0]=(unsigned char)(x>>24); dst[1]=(unsigned char)(x>>16);
    dst[2]=(unsigned char)(x>>8); dst[3]=(unsigned char)x;
}
static size_t png_chunk(unsigned char *dst,const char type[4],const unsigned char *body,size_t n)
{
    store_u32(dst,(uint32_t)n); memcpy(dst+4,type,4);
    if(n) memcpy(dst+8,body,n);
    uint32_t crc=0xffffffffu;
    for(size_t i=4;i<8+n;++i) {
        crc ^= dst[i];
        for(int bit=0;bit<8;++bit) crc=(crc>>1)^((0u-(crc&1u))&0xedb88320u);
    }
    store_u32(dst+8+n,~crc);
    return 12+n;
}

static size_t glass_png(unsigned char *png)
{
    enum { RAW=(GLASS_W+1)*GLASS_H };
    unsigned char header[13]={0}, z[RAW+11]={0x78,0x01,1};
    store_u32(header,GLASS_W); store_u32(header+4,GLASS_H);
    header[8]=8; header[9]=3;
    unsigned inv = 0xffffu ^ RAW;
    z[3]=RAW&255; z[4]=RAW>>8; z[5]=inv&255; z[6]=inv>>8;
    uint32_t a=1,b=0;
    for(int y=0;y<GLASS_H;++y) {
        unsigned char *row=z+7+y*(GLASS_W+1);
        row[0]=0; memcpy(row+1,glass+y*GLASS_W,GLASS_W);
        for(int x=0;x<=GLASS_W;++x) { a=(a+row[x])%65521; b=(b+a)%65521; }
    }
    store_u32(z+7+RAW,(b<<16)|a);
    memcpy(png,"\211PNG\r\n\032\n",8);
    size_t n=8;
    n+=png_chunk(png+n,"IHDR",header,sizeof header);
    n+=png_chunk(png+n,"PLTE",&phosphors[0][0],sizeof phosphors);
    unsigned char alpha[GLASS_CLEAR+1];
    memset(alpha,255,GLASS_CLEAR); alpha[GLASS_CLEAR]=0;
    n+=png_chunk(png+n,"tRNS",alpha,sizeof alpha);
    n+=png_chunk(png+n,"IDAT",z,sizeof z);
    return n+png_chunk(png+n,"IEND",NULL,0);
}

static void send64(const unsigned char *p,size_t n)
{
    static const char digits[]="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for(size_t i=0;i<n;i+=3) {
        unsigned v=(unsigned)p[i]<<16;
        if(i+1<n) v|=(unsigned)p[i+1]<<8;
        if(i+2<n) v|=p[i+2];
        putchar(digits[v>>18]); putchar(digits[(v>>12)&63]);
        putchar(i+1<n?digits[(v>>6)&63]:'='); putchar(i+2<n?digits[v&63]:'=');
    }
}

static void inline_glass(int w,int h)
{
    /* Filtered pixels, zlib wrapper, signature and five PNG chunks. */
    unsigned char png[GLASS_N+GLASS_H+11+8+5*12+13+sizeof phosphors+GLASS_CLEAR+1];
    size_t n=glass_png(png);
    if(frontend==FE_ITERM) {
        printf("\033]1337;File=inline=1;size=%zu;width=%d;height=%d;preserveAspectRatio=0:",n,w,h);
        send64(png,n); putchar('\a');
    } else {
        size_t pos=0;
        while(pos<n) {
            size_t chunk=n-pos < 3072 ? n-pos : 3072;
            int more=pos+chunk<n;
            if(!pos) printf("\033_Ga=T,f=100,i=%u,p=1,q=2,C=1,c=%d,r=%d,m=%d;",
                           (unsigned)glass_id,w,h,more);
            else printf("\033_Gm=%d;",more);
            send64(png+pos,chunk); fputs("\033\\",stdout); pos+=chunk;
        }
        glass_sent=1;
    }
}

static void sixel_glass(int w,int h)
{
    /* Device pixels matter for sixel. Bound the bitmap on very large displays. */
    struct winsize ws=dimensions();
    int sx=ws.ws_xpixel && ws.ws_col ? ws.ws_xpixel/ws.ws_col : 8;
    int sy=ws.ws_ypixel && ws.ws_row ? ws.ws_ypixel/ws.ws_row : 16;
    int width=w*sx, height=h*sy;
    if(width>768) width=768;
    if(height>256) height=256;
    fputs("\033P0;1q",stdout);
    printf("\"1;1;%d;%d",width,height);
    for(int i=0;i<GLASS_CLEAR;++i) printf("#%d;2;%d;%d;%d",i,phosphors[i][0]*100/255,
                                  phosphors[i][1]*100/255,phosphors[i][2]*100/255);
    for(int y=0;y<height;y+=6) {
        for(int c=0;c<GLASS_CLEAR;++c) {
            printf("#%d",c);
            int prior=-1,run=0;
            for(int x=0;x<=width;++x) {
                int bits=-1;
                if(x<width) {
                    bits=0;
                    for(int k=0;k<6 && y+k<height;++k)
                        if(glass[(y+k)*GLASS_H/height*GLASS_W + x*GLASS_W/width]==c) bits |= 1<<k;
                }
                if(bits!=prior && run) {
                    if(run>3) printf("!%d%c",run,prior+63);
                    else while(run--) putchar(prior+63);
                    run=0;
                }
                prior=bits; ++run;
            }
            putchar('$');
        }
        if(y+6<height) putchar('-');
    }
    fputs("\033\\",stdout);
}

static void cell_ink(int fg,int bg)
{
    if(direct_rgb) printf("\033[38;2;%u;%u;%u",phosphors[fg][0],phosphors[fg][1],phosphors[fg][2]);
    else printf("\033[38;5;%d",ink256[fg]);
    if(bg==GLASS_CLEAR) fputs(";49m",stdout);
    else if(direct_rgb) printf(";48;2;%u;%u;%um",phosphors[bg][0],phosphors[bg][1],phosphors[bg][2]);
    else printf(";48;5;%dm",ink256[bg]);
}
static void show_glass(int row,int col,int w,int h)
{
    printf("\0337\033[%d;%dH",row,col);
    if(color && (frontend==FE_KITTY || frontend==FE_ITERM)) inline_glass(w,h);
    else if(color && frontend==FE_CONTOUR) sixel_glass(w,h);
    else {
        static const char shades[]=" .:+*ox#%@+=-.~O:ox++=";
        for(int y=0;y<h;++y) {
            int last=-1, in_run=0;
            for(int x=0;x<w;++x) {
                int srcx=(2*x+1)*GLASS_W/(2*w);
                int ty=(4*y+1)*GLASS_H/(4*h), by=(4*y+3)*GLASS_H/(4*h);
                int fg=glass[ty*GLASS_W+srcx], bg=glass[by*GLASS_W+srcx];
                if(fg==GLASS_CLEAR && bg==GLASS_CLEAR) { in_run=0; continue; }
                if(!in_run) printf("\033[%d;%dH",row+y,col+x);
                int lower=fg==GLASS_CLEAR;
                if(lower) { fg=bg; bg=GLASS_CLEAR; }
                if(color) {
                    int pair=fg*(GLASS_CLEAR+1)+bg;
                    if(pair!=last) cell_ink(fg,bg);
                    fputs(lower ? "▄" : "▀",stdout); last=pair;
                } else putchar(shades[fg]);
                in_run=1;
            }
        }
    }
    fputs("\033[0m\0338",stdout);
}

static void shell_mark(char mark)
{
    if (frontend == FE_ITERM || frontend == FE_KITTY || frontend == FE_CONTOUR ||
        (frontend == FE_VTE && atoi(getenv("VTE_VERSION") ? getenv("VTE_VERSION") : "0") >= 7700))
        printf("\033]133;%c\033\\",mark);
}
/* A finite poll slice keeps signal flags observable across the poll boundary. */
static int input_event(unsigned char *byte, int timeout_ms)
{
    int64_t deadline = monotonic_ms() + timeout_ms;
    for (;;) {
        if (stopping) return -1;
        window_tick();
        if (suspending) {
            int was_alternate = alt_screen;
            suspending = 0;
            leave_terminal();
            listen_for(SIGTSTP, SIG_DFL);
            raise(SIGTSTP);
            listen_for(SIGTSTP, catch_signal);
            if (!enter_terminal()) return -1;
            resume_directory();
            switch_screen(was_alternate);
            if (pager_active) pager_tracking(1);
            if (final_input) final_tracking(1);
            return -3;
        }
        if (resizing) { resizing = 0; return -2; }
        int wait = 500;
        if (timeout_ms >= 0) {
            int64_t left = deadline - monotonic_ms();
            if (left <= 0) wait = 0;
            else if (left < wait) wait = (int)left;
        }
        struct pollfd fd = {STDIN_FILENO, POLLIN, 0};
        wait = retry_tick(wait);
        int ready = poll(&fd, 1, wait);
        if (ready > 0) {
            ssize_t n = read(STDIN_FILENO, byte, 1);
            if (n == 1) return 1;
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        if (ready < 0 && errno != EINTR) return -1;
        if (timeout_ms >= 0 && monotonic_ms() >= deadline) return 0;
    }
}

enum { SESSION_ROWS = 192, SESSION_LINE = 4352, LOG_VIEW = 4096 };
static char recording[SESSION_ROWS][SESSION_LINE], snapshot[LOG_VIEW];
static unsigned long next_row, command_end;
static int following, done;
/* Read a snapshot, print something recognisable, then find it in a new
   snapshot. Live following also works when reached independently. */
static int log_observation;
static unsigned long feedback_pass;
static char log_witness[SESSION_LINE];
static char phosphor[40];

static void record(const char *s)
{
    snprintf(recording[next_row % SESSION_ROWS], SESSION_LINE, "%s", s);
    ++next_row;
}

static void take_snapshot(void)
{
    /* Work backwards to keep complete, chronological lines in the read view. */
    unsigned long first = next_row;
    size_t n = 0;
    while (first && next_row - first < SESSION_ROWS) {
        size_t length = strlen(recording[(first - 1) % SESSION_ROWS]) + 1;
        if (length >= sizeof snapshot - n) break;
        --first;
        n += length;
    }
    n = 0;
    for (unsigned long i = first; i < next_row; ++i) {
        const char *s = recording[i % SESSION_ROWS];
        size_t length = strlen(s);
        memcpy(snapshot + n, s, length);
        n += length;
        snapshot[n++] = '\n';
    }
    snapshot[n] = 0;
}

static const char *journal_snapshot(void) { return snapshot; }

static const char *teacher_ink = "", *example_ink = "";

static void init_teaching_ink(void)
{
    const char *no_color = getenv("NO_COLOR"), *term = getenv("TERM");
    if ((no_color && *no_color) || (term && !strcmp(term, "dumb"))) return;
    /* COLORFGBG's final field is the background palette index. */
    const char *setting = getenv("COLORFGBG");
    const char *last = setting ? strrchr(setting, ';') : NULL;
    const char *bg = last ? last + 1 : "";
    size_t digits = strspn(bg, "0123456789");
    int index = digits && digits <= 3 && !bg[digits] ? atoi(bg) : -1;
    int dark = index == 0 || index == 16 || (index >= 232 && index <= 243);
    int light = index == 7 || index == 15 || index == 231 || (index >= 244 && index <= 255);
    if (!color) {
        if (term && (!strncmp(term, "xterm", 5) || !strncmp(term, "screen", 6) ||
                     !strncmp(term, "tmux", 4) || !strncmp(term, "rxvt", 4) || !strcmp(term, "linux"))) {
            teacher_ink = light ? "\033[34m" : "\033[36m";
            example_ink = dark ? "\033[1;33m" : "\033[1m";
        }
    } else if (dark) {
        teacher_ink = index >= 240 ? "\033[38;5;195m" : "\033[38;5;80m";
        example_ink = index >= 240 ? "\033[1;38;5;230m" : "\033[1;38;5;222m";
    } else if (light) {
        int gray = index >= 244 && index <= 250;
        teacher_ink = gray ? "\033[38;5;17m" : "\033[38;5;24m";
        example_ink = gray ? "\033[1;38;5;16m" : "\033[1;38;5;94m";
    } else {
        /* Similar midrange luminance on both hues keeps them legible on
           black or white without painting over the profile's background. */
        teacher_ink = "\033[38;5;29m";
        example_ink = "\033[1;38;5;131m";
    }
}

static void tutorial_line(const char *prefix, const char *ink, const char *fmt, va_list ap)
{
    fputs(ink, stdout);
    fputs(prefix, stdout);
    vprintf(fmt, ap);
    if (*ink) fputs("\033[0m", stdout);
    fputs("\r\n", stdout);
}

static void note(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    tutorial_line("# ", teacher_ink, fmt, ap);
    va_end(ap);
}

static void example_command(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    tutorial_line("  ", example_ink, fmt, ap);
    va_end(ap);
}

static void emit(const char *s)
{
    fputs(s, stdout);
    fputs("\r\n", stdout);
    if (!strchr(s, '\033')) record(s);
    else {
        char plain[SESSION_LINE];
        size_t used = 0;
        while (*s && used + 1 < sizeof plain) {
            if (s[0] == '\033' && s[1] == '[') {
                size_t n = strspn(s + 2, "0123456789;");
                if (s[2+n] == 'm') { s += 3+n; continue; }
            }
            plain[used++] = *s++;
        }
        plain[used] = 0;
        record(plain);
    }
}

static void problem(const char *fmt, ...)
{
    char s[SESSION_LINE];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    emit(s);
}

static const char session_path[] = "/workshop/notes/session.log";
static const char index_path[] = "/workshop/notes/index.txt";

/* The display error follows a file through copies. Replacing the file drops
   its previous signal; appending leaves a trace at the end of the new line. */
struct trace {
    char path[160], last_write[1025];
    unsigned depth, reads, accent_reads, matches;
    int accent;
};
static struct trace traces[64];
static int trace_count;

static struct trace *trace_for(const char *path, int create)
{
    for (int i = 0; i < trace_count; ++i)
        if (!strcmp(traces[i].path, path)) return &traces[i];
    if (!create || trace_count == 64) return NULL;
    struct trace *t = &traces[trace_count++];
    snprintf(t->path, sizeof t->path, "%s", path);
    return t;
}

static void overwritten_file(const char *to)
{
    struct trace *t = trace_for(to, 0);
    if (t) {
        t->depth = t->reads = t->accent_reads = t->matches = 0;
        t->accent = 0;
        t->last_write[0] = 0;
    }
}

static void copied_file(const char *from, const char *to)
{
    struct trace *src = trace_for(from, 0), *dst = trace_for(to, 1);
    if (!dst) return;
    dst->depth = src && src->depth < 3 ? src->depth + 1 : (src ? 3 : 1);
    dst->reads = dst->accent_reads = dst->matches = 0;
    dst->accent = src && src->accent;
    snprintf(dst->last_write, sizeof dst->last_write, "%s", src ? src->last_write : "");
}

static void remember_write(const char *to, const char *text, size_t length)
{
    struct trace *t = trace_for(to, 1);
    if (!t || !length) return;
    if (text[length - 1] == '\n') --length;
    size_t start = length;
    while (start && text[start - 1] != '\n') --start;
    snprintf(t->last_write, sizeof t->last_write, "%.*s", (int)(length - start), text + start);
    t->matches = 0;
}

static void capture_follow(const char *path)
{
    following = !strcmp(path, session_path);
}

static int edit_history_line(int index, char *out, size_t cap);
static void manual_reference(const char *cmd);

/* Misread the original UTF-8 bytes of the accented character. A copy passes
   the same bytes through that bad conversion one more time. */
static uint32_t byte_scalar(unsigned char b)
{
    static const uint16_t cp1252[32] = {
        0x20ac,0xfffd,0x201a,0x0192,0x201e,0x2026,0x2020,0x2021,
        0x02c6,0x2030,0x0160,0x2039,0x0152,0xfffd,0x017d,0xfffd,
        0xfffd,0x2018,0x2019,0x201c,0x201d,0x2022,0x2013,0x2014,
        0x02dc,0x2122,0x0161,0x203a,0x0153,0xfffd,0x017e,0x0178
    };
    return b >= 128 && b < 160 ? cp1252[b - 128] : b;
}

static void misread_accent(char out[64], unsigned depth)
{
    /* The only input here is the two bytes of é. The deepest copy takes
       four passes through Windows-1252; its result fits in 64 bytes. */
    unsigned char buf[64] = {0xc3, 0xa9};
    size_t count = 2;
    for (unsigned i = 0; i <= depth; ++i) {
        size_t n = 0;
        for (size_t j = 0; j < count; ++j) {
            uint32_t cp = byte_scalar(buf[j]);
            if (cp >= 0x800) {
                out[n++] = (char)(0xe0 | (cp >> 12));
                out[n++] = (char)(0x80 | ((cp >> 6) & 63));
            } else out[n++] = (char)(0xc0 | (cp >> 6));
            out[n++] = (char)(0x80 | (cp & 63));
        }
        memcpy(buf, out, n);
        count = n;
    }
    out[count] = 0;
}

static const char *end_fragment(const char *s, int cells)
{
    const char *end = s + strlen(s), *p = end;
    while (p > s && cells > 0) {
        const char *q = p - 1;
        while (q > s && ((unsigned char)*q & 0xc0) == 0x80) --q;
        int w;
        if (term_glyph(q, (size_t)(p - q), &w) < 0 || w > cells) break;
        cells -= w;
        p = q;
    }
    return p;
}

/* Keep a base and its combining marks together, including when a Chinese
   character occupies two cells or the line has trailing whitespace. */
static const char *last_printed_glyph(const char *s, int *bytes, int *width)
{
    const char *last = NULL;
    size_t len = strlen(s);
    *bytes = *width = 0;
    for (size_t i = 0; i < len;) {
        mbstate_t state = {0};
        wchar_t wc;
        size_t n = mbrtowc(&wc, s + i, len - i, &state);
        if (n == (size_t)-1 || n == (size_t)-2) { ++i; continue; }
        int w = wcwidth(wc);
        if (w > 0 && !iswspace(wc)) {
            last = s + i;
            *width = w;
            *bytes = (int)n;
        } else if (!w && last && last + *bytes == s + i) {
            *bytes += (int)n;
        }
        i += n;
    }
    return last;
}

enum ink_fault { DROP_ACCENT, SPLIT_ACCENT, REPEAT_EDGE, REPEAT_LABEL, LOG_MASK };

/* Both frames belong to this output row. Write the full faulty frame, then
   repaint from the saved column. A pending keystroke cuts the exposure short
   without consuming input. Nothing from the first frame enters a file. */
static int file_overprint(const char *s, enum ink_fault fault, unsigned depth)
{
    int bytes, width, hold;
    const char *p;
    if (fault == DROP_ACCENT || fault == SPLIT_ACCENT) {
        p = strstr(s, "é");
        if (!p) return 0;
        bytes = 2;
        width = 1;
    } else {
        p = last_printed_glyph(s, &bytes, &width);
        if (!p) return 0;
    }

    char faulty[64];
    const char *ink = color ? "\033[38;5;131m" : "\033[7m";
    const char *mark = p;
    size_t n = (size_t)bytes;
    int extra = 0;
    if (fault == DROP_ACCENT) {
        mark = "e"; n = 1; hold = 195;
        ink = ""; /* A missing accent is visible in an otherwise ordinary row. */
    } else if (fault == SPLIT_ACCENT) {
        misread_accent(faulty, depth);
        mark = faulty; n = strlen(faulty);
        extra = ed_cells(mark,n) - width;
        hold = 220 + 35 * (int)depth;
    } else if (fault == LOG_MASK) {
        mark = glyph_tier && glyph_fits(0x2592,1) ? (width == 2 ? "▒▒" : "▒") : (width == 2 ? "##" : "#");
        n = strlen(mark); hold = 325;
    } else {
        if (fault == REPEAT_LABEL && ed_cells(s,strlen(s)) <= 8) {
            /* The second identical row carries a second impression of the label. */
            p = s;
            bytes = (int)strlen(s);
            mark = p;
            n = (size_t)bytes;
            width = ed_cells(p,n);
        }
        extra = width;
        hold = fault == REPEAT_LABEL ? 295 : 255;
    }

    struct pollfd input = {STDIN_FILENO, POLLIN, 0};
    if (strpbrk(s,"\t\033") || ed_cells(s,strlen(s)) + extra >= screen_cols() ||
        stopping || resizing || suspending || poll(&input,1,0) != 0) return 0;
    fwrite(s,1,(size_t)(p-s),stdout);
    fputs("\0337",stdout);
    if (fault == REPEAT_EDGE || fault == REPEAT_LABEL) fwrite(p,1,(size_t)bytes,stdout);
    fputs(ink,stdout);
    fwrite(mark,1,n,stdout);
    if (*ink) fputs("\033[0m",stdout);
    fputs(p + bytes,stdout);
    fputs("\0338",stdout);
    fflush(stdout);
    (void)poll(&input,1,hold);
    fputs(p,stdout);
    fputs("\033[K\r\n",stdout);
    fflush(stdout);
    record(s);
    return 1;
}

static void play_log_line(const char *s, int visible)
{
    int depth = experience();
    static unsigned long masked_command;
    if (!following && visible && log_observation == 2 && masked_command != command_end &&
        !strcmp(log_witness,s) && file_overprint(s,LOG_MASK,0)) {
        masked_command = command_end;
        return;
    }
    if (!following || feedback_pass < 3 || !*s ||
        (feedback_pass < 6 && (next_row + feedback_pass) % 3 != 0)) {
        if (visible) emit(s); else record(s);
        return;
    }

    /* A delayed colour channel reproduces the very last cells of this row.
       The recorder hears the duplicate too; grep on session.log can find it. */
    int bytes, width;
    const char *edge = last_printed_glyph(s,&bytes,&width);
    if (!edge) { if (visible) emit(s); else record(s); return; }
    const char *suffix = feedback_pass < 6 ? edge : end_fragment(s,4);
    size_t suffix_len = feedback_pass < 6 ? (size_t)bytes : strlen(suffix);
    size_t edge_len = feedback_pass < 5 ? 0 : (size_t)bytes;
    char captured[SESSION_LINE];
    size_t used = 0;
    const char *parts[] = {s, " ", suffix, edge};
    const size_t lengths[] = {strlen(s), 1, suffix_len, edge_len};
    for (size_t i = 0; i < sizeof parts / sizeof *parts; ++i) {
        size_t room = sizeof captured - 1 - used, length = lengths[i];
        size_t n = length < room ? length : room;
        if (n < length) {
            while (n && ((unsigned char)parts[i][n] & 0xc0) == 0x80) --n;
        }
        memcpy(captured + used, parts[i], n);
        used += n;
        if (n < length) break;
    }
    captured[used] = 0;
    if (visible) {
        fputs(s, stdout);
        fputs(color ? "\033[38;5;131m " : "\033[2m ", stdout);
        fwrite(suffix,1,suffix_len,stdout);
        fputs(color ? "\033[38;5;73m" : "", stdout);
        fwrite(edge,1,edge_len,stdout);
        if (depth >= 3) overprint(edge,edge_len,(unsigned)next_row);
        fputs("\033[0m\r\n", stdout);
    }
    record(captured);
}


static void clear_display(void)
{
    fputs("\033[H\033[2J", stdout);
    if (phosphor[0]) {
        /* Erasing the text leaves one fading fragment of the last held scan. */
        int x = screen_cols() * 2 / 3;
        printf("\0337\033[2;%dH\033[2m%s\033[0m\0338", x > 0 ? x : 1, phosphor);
        phosphor[0] = 0;
    }
}
/* The practice volume is private to this process. session.log is a view of
   the transcript at the instant a command starts reading it. */
enum { SH_ROOT, SH_HOME, SH_NOTES, SH_README, SH_INDEX, SH_LOG, SH_KEYS, SH_TAGS, SH_FORMAT, SH_INITIAL };
enum { SH_CAP = 4096, SH_OUT_CAP = 8192, SH_FILES = 64, SH_NAME = 64, SH_PATH = 160 };
struct sh_file {
    int parent, directory;
    char name[SH_NAME], path[SH_PATH], data[SH_CAP];
    time_t modified;
};
static struct sh_file sh_files[SH_FILES];
static int sh_count, sh_here, sh_draft, lesson;
static int edited_draft = -1, retry_lesson = -1;
static char sh_mark[SH_CAP];
enum sh_topic {
    T_PWD, T_LS, T_CD, T_UP, T_ABS, T_DETAIL, T_MAN, T_CAT, T_LESS, T_HEAD, T_TAIL,
    T_CP, T_CMP, T_NANO, T_WRITE, T_APPEND, T_GREP, T_PIPE, T_CUT, T_WC, T_SORT, T_UNIQ,
    T_SYSTEM, T_MACHINE, T_HISTORY, T_LOG, T_FOLLOW, T_COUNT
};
static unsigned char learned[T_COUNT];
static int complex_pipeline, queried_terminal;
static void manual_open(int chapter);
static void pager_open(const char *path, const char *text);
static void final_reader(const char *reason, unsigned field, size_t bytes_written);
static int experience(void)
{
    if (learned[T_FOLLOW] || (complex_pipeline && learned[T_LOG])) return 4;
    if (learned[T_LOG] || complex_pipeline || (learned[T_PIPE] && learned[T_APPEND])) return 3;
    if (learned[T_PIPE] || learned[T_CMP] || learned[T_APPEND]) return 2;
    if ((learned[T_ABS] && learned[T_DETAIL] && learned[T_MAN]) || queried_terminal || learned[T_NANO] || learned[T_CUT] || learned[T_CP] || (learned[T_HEAD] && learned[T_TAIL])) return 1;
    return 0;
}
static int guide_enabled;

static const char *shell_cwd(void) { return sh_files[sh_here].path; }

/* Shell and utility presentation use only inherited data. PS1 is a display
   template here: expand a single-line subset, never launch a shell for it. */
static char style_user[128], style_group[128], style_host[256];
static char style_plain[512], style_painted[1024];
static int style_zsh, style_ssh, style_bsd;
static int style_less_numbers, style_more, style_cat, style_man_numbers, style_manwidth;
static int style_less_once, style_man_once;

static const char *style_env(const char *key)
{
    const char *s = getenv(key);
    return s ? s : "";
}

static int style_flag(const char *options, char flag)
{
    while (*options) {
        options += strspn(options, " \t");
        size_t n = strcspn(options, " \t");
        if (!n) break;
        if (*options == '-' && options[1] != '-' &&
            n > 1 && memchr(options + 1, flag, n - 1)) return 1;
        options += n;
    }
    return 0;
}

static void env_style_init(void)
{
    struct passwd *pw = getpwuid(geteuid());
    if (pw) snprintf(style_user, sizeof style_user, "%s", pw->pw_name);
    else snprintf(style_user, sizeof style_user, "%lu", (unsigned long)geteuid());
    struct group *gr = getgrgid(getegid());
    if (gr) snprintf(style_group, sizeof style_group, "%s", gr->gr_name);
    else snprintf(style_group, sizeof style_group, "%lu", (unsigned long)getegid());
    if (gethostname(style_host, sizeof style_host - 1) < 0) strcpy(style_host,"localhost");
    style_host[sizeof style_host - 1] = 0;
    setlocale(LC_COLLATE, "");
    setlocale(LC_TIME, "");
#ifdef LC_MESSAGES
    setlocale(LC_MESSAGES, "");
#endif
    const char *shell = strrchr(style_env("SHELL"), '/');
    style_zsh = !strcmp(shell ? shell+1 : style_env("SHELL"), "zsh");
    style_ssh = *style_env("SSH_CONNECTION") || *style_env("SSH_TTY") || *style_env("SSH_CLIENT");
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__) || defined(__DragonFly__)
    style_bsd = 1;
#endif
    /* Homebrew's gnubin directory may be ahead of /bin even on a BSD host. */
    const char *dirs = getenv("PATH");
    while (style_bsd && dirs) {
        size_t n = strcspn(dirs, ":");
        char exe[PATH_MAX], resolved[PATH_MAX];
        int len = n < sizeof exe - 4 ?
            snprintf(exe, sizeof exe, "%.*s/ls", n ? (int)n : 1, n ? dirs : ".") : -1;
        if (len >= 0 && (size_t)len < sizeof exe && access(exe, X_OK) == 0) {
            if (strstr(exe, "/gnubin/") || (realpath(exe, resolved) &&
                (strstr(resolved, "/coreutils/") || strstr(resolved, "/bin/gls")))) style_bsd = 0;
            break;
        }
        dirs = dirs[n] ? dirs+n+1 : NULL;
    }
    const char *pager = style_env("MANPAGER");
    if (!*pager) pager = style_env("PAGER");
    pager += strspn(pager," \t");
    size_t n = strcspn(pager," \t");
    const char *base = pager;
    for (size_t i = 0; i < n; ++i) if (pager[i] == '/') base = pager + i + 1;
    size_t binlen = (size_t)(pager + n - base);
    style_cat = binlen == 3 && !memcmp(base,"cat",3);
    style_more = binlen == 4 && !memcmp(base,"more",4);
    int less = !n || (binlen == 4 && !memcmp(base,"less",4));
    style_less_numbers = style_flag(style_env("LESS"),'N');
    style_less_once = style_flag(style_env("LESS"),'F');
    style_man_numbers = less && (style_less_numbers || style_flag(pager+n,'N'));
    style_man_once = less && (style_less_once || style_flag(pager+n,'F'));
    const char *v = style_env("MANWIDTH");
    if (*v && strspn(v,"0123456789") == strlen(v)) {
        long width = strtol(v,NULL,10);
        if (width >= 2 && width <= INT_MAX) style_manwidth = (int)width;
    }
}

static int style_prompt(const char *fmt)
{
    const char *cwd = shell_cwd(), *base = strrchr(cwd, '/');
    char home[SH_PATH + 2], short_host[sizeof style_host];
    snprintf(home,sizeof home,"%s%s", (!strcmp(cwd,"/workshop") || !strncmp(cwd,"/workshop/",10)) ? "~" : "",
             (!strcmp(cwd,"/workshop") || !strncmp(cwd,"/workshop/",10)) ? cwd + 9 : cwd);
    snprintf(short_host,sizeof short_host,"%.*s",(int)strcspn(style_host,"."),style_host);
    size_t a = 0, b = 0;
    int seen_color = 0;
    while (*fmt) {
        const char *v = NULL;
        char atom[48] = "";
        size_t n = 0;
        int sgr = 0;
        if (*fmt == '`' || (*fmt == '$' && (fmt[1] == '(' || fmt[1] == '{'))) return 0;
        if (*fmt == '\033' || (fmt[0] == '\\' && (fmt[1] == 'e' || fmt[1] == 'E' || !strncmp(fmt,"\\033",4)))) {
            fmt += *fmt == '\033' ? 1 : fmt[1] == '0' ? 4 : 2;
            if (*fmt++ != '[') return 0;
            size_t k = strspn(fmt,"0123456789;");
            if (k > 32 || fmt[k] != 'm') return 0;
            snprintf(atom,sizeof atom,"\033[%.*sm",(int)k,fmt);
            fmt += k + 1; v = atom; sgr = 1;
        } else if (*fmt == '\\') {
            char ch = *++fmt;
            if (!ch) return 0;
            ++fmt;
            switch(ch) {
                case '[': case ']': continue;
                case 'u': v = style_user; break;
                case 'h': v = short_host; break;
                case 'H': v = style_host; break;
                case 'w': v = home; break;
                case 'W': v = !strcmp(home,"~") ? "~" : base && base[1] ? base+1 : "/"; break;
                case '$': v = geteuid() ? "$" : "#"; break;
                case 's': v = "newbie-shell"; break;
                case '\\': v = "\\"; break;
                default: return 0;
            }
        } else if (style_zsh && fmt[0] == '%') {
            ++fmt;
            if (!strncmp(fmt,"1~",2)) { fmt+=2; v = !strcmp(home,"~") ? "~" : base && base[1] ? base+1 : "/"; }
            else {
                char ch = *fmt;
                if (!ch) return 0;
                ++fmt;
                switch(ch) {
                    case 'n': v=style_user; break;
                    case 'm': v=short_host; break;
                    case 'M': v=style_host; break;
                    case '~': v=home; break;
                    case '/': case 'd': v=cwd; break;
                    case '#': v=geteuid() ? "%" : "#"; break;
                    case '%': v="%"; break;
                    case '{': case '}': continue;
                    case 'B': case 'b': case 'f':
                        v= ch=='B' ? "\033[1m" : ch=='b' ? "\033[22m" : "\033[39m"; sgr=1; break;
                    case 'F': {
                        const char *const names[]={"black","red","green","yellow","blue","magenta","cyan","white"};
                        if (*fmt++ != '{') return 0;
                        size_t k = strcspn(fmt,"}");
                        if (!k || !fmt[k]) return 0;
                        int index=-1;
                        for (int i=0;i<8;++i)
                            if (k==strlen(names[i]) && !memcmp(fmt,names[i],k)) index=i;
                        if (index >= 0) snprintf(atom,sizeof atom,"\033[%dm",30+index);
                        else if (k<=3 && strspn(fmt,"0123456789")==k && atoi(fmt)<=255)
                            snprintf(atom,sizeof atom,"\033[38;5;%dm",atoi(fmt));
                        else return 0;
                        fmt+=k+1; v=atom; sgr=1; break;
                    }
                    default: return 0;
                }
            }
        } else if (!strncmp(fmt,"$PWD",4) && !isalnum((unsigned char)fmt[4]) && fmt[4]!='_') {
            fmt+=4; v=cwd;
        } else {
            int cells;
            int k = term_glyph(fmt,strlen(fmt),&cells);
            if (k < 1) return 0;
            v=fmt; n=(size_t)k; fmt+=k;
        }
        if (!n) n=strlen(v);
        if (sgr && *style_env("NO_COLOR")) continue;
        if (!sgr) {
            if (n >= sizeof style_plain - a) return 0;
            memcpy(style_plain+a,v,n); a+=n;
        } else seen_color=1;
        if (n >= sizeof style_painted - b - 4) return 0;
        memcpy(style_painted+b,v,n); b+=n;
    }
    if (!a) return 0;
    if (seen_color) { memcpy(style_painted+b,"\033[0m",4); b+=4; }
    style_painted[b]=style_plain[a]=0;
    return 1;
}

static const char *style_prompt_text(void)
{
    const char *ps = style_env("PS1");
    if (*ps && style_prompt(ps)) return style_plain;
    const char *fmt = style_zsh ? "%n@%m %~ %# " : "\\u@\\h:\\w\\$ ";
    if (style_ssh) fmt = style_zsh ? "[ssh] %n@%m %~ %# " : "[ssh] \\u@\\h:\\w\\$ ";
    if (!style_prompt(fmt)) {
        strcpy(style_plain, "newbie-shell$ ");
        strcpy(style_painted,style_plain);
    }
    return style_plain;
}

static void sh_seed(int id, int parent, int dir, const char *name, const char *data)
{
    struct sh_file *f = &sh_files[id];
    f->parent = parent;
    f->directory = dir;
    f->modified = time(NULL);
    snprintf(f->name, sizeof f->name, "%s", name);
    if (id == SH_ROOT) strcpy(f->path, "/");
    else if (parent == SH_ROOT) snprintf(f->path, sizeof f->path, "/%s", name);
    else {
        /* Only the seeded directories can be parents. Their longest path plus
           one SH_NAME component fits in SH_PATH. */
        size_t base = strlen(sh_files[parent].path);
        memcpy(f->path, sh_files[parent].path, base);
        f->path[base++] = '/';
        memcpy(f->path + base, name, strlen(name) + 1);
    }
    snprintf(f->data, sizeof f->data, "%s", data);
}

static void shell_init(void)
{
    lesson = 0;
    guide_enabled = 1;
    sh_mark[0] = 0;
    sh_draft = -1;
    sh_here = SH_HOME;
    sh_count = SH_INITIAL;
    sh_seed(SH_ROOT, SH_ROOT, 1, "", "");
    sh_seed(SH_HOME, SH_ROOT, 1, "workshop", "");
    sh_seed(SH_NOTES, SH_HOME, 1, "notes", "");
    sh_seed(SH_README, SH_HOME, 0, "readme.txt",
            ui_english ?
            "notes/index.txt holds some everyday reminders. Copy it to make your own draft.\n"
            "notes/session.log records commands and output from this session.\n" :
            "notes/index.txt 是一页日常备忘。可以把它复制成自己的草稿。\n"
            "notes/session.log 自动记录本次会话的命令和输出。\n");
    sh_seed(SH_INDEX, SH_NOTES, 0, "index.txt",
            ui_english ?
            "08:40  Return library books\n"
            "12:15  café / lunch\n"
            "18:30  Pick up a battery\n" :
            "08:40  归还图书\n12:15  café / 午餐\n18:30  买一节电池\n");
    sh_seed(SH_LOG, SH_NOTES, 0, "session.log", "");
    sh_seed(SH_TAGS, SH_NOTES, 0, "tags.txt", "work\nhome\nwork\nread\nhome\nread\nread\n");
    sh_seed(SH_FORMAT, SH_NOTES, 0, ".format", "encoding=UTF-8\nlines=LF\n");
    sh_seed(SH_KEYS, SH_NOTES, 0, "keys.txt",
        ui_english ?
        "Command-line desk reference\n"
        "\n"
        "Editing a command\n"
        "  Return       Submit the current line.\n"
        "  Space        Separate the command and its arguments.\n"
        "  Left/Right   Move the cursor within the line.\n"
        "  Up/Down      Recall an earlier or later command.\n"
        "  Ctrl-A       Move to the beginning of the line.\n"
        "  Ctrl-E       Move to the end of the line.\n"
        "  Ctrl-U       Remove text before the cursor.\n"
        "  Ctrl-K       Remove text after the cursor.\n"
        "  Ctrl-W       Remove the previous word.\n"
        "  Tab          Complete a command or filename.\n"
        "\n"
        "Directories\n"
        "  /            Start of an absolute path, or a separator.\n"
        "  .            This directory.\n"
        "  ..           Its parent directory.\n"
        "  pwd          Print the current path.\n"
        "  cd           Change the working directory.\n"
        "  ls -p        Mark directories with a trailing slash.\n"
        "\n"
        "Reading and writing\n"
        "  cat          Print the entire file.\n"
        "  less         Read a file a page at a time.\n"
        "  head / tail  Read the first or last lines.\n"
        "  nano         Edit text directly. ^O saves and ^X exits.\n"
        "  >            Send output to a file, replacing its text.\n"
        "  >>           Append output to the end of a file.\n"
        "  |            Pass output from one command into another.\n"
        "  wc -l        Count newline characters.\n"
        "  grep -F      Find lines containing literal text.\n"
        "  cut -d :     Use a colon as a field separator with -f.\n"
        "\n"
        "Getting help\n"
        "  man          Open the handbook contents.\n"
        "  help         List available commands.\n"
        "  hint         Show a step that applies here.\n" :
        "命令行案头速查\n\n"
        "输入一行\n  提示符  后面是你输入命令的位置。\n"
        "  Return  将整行交给 shell。\n  空格    分隔命令名和各个参数。\n"
        "  左右键  在行内移动光标。\n  ↑ / ↓   调出旧命令，再修改或运行。\n"
        "  Ctrl-A  去行首。\n  Ctrl-E  去行尾。\n  Ctrl-U  删除光标前的内容。\n"
        "  Ctrl-K  删除光标后的内容。\n  Ctrl-W  删除前一个词。\n"
        "  Tab     补全命令或文件名。\n\n"
        "认路\n  /       路径的起点，也是名称之间的分隔符。\n"
        "  .       当前目录。\n  ..      当前目录的上一层。\n"
        "  pwd     打印当前位置。\n  cd      改变后续命令的工作目录。\n"
        "  ls -p   给目录名加上斜线。\n\n"
        "读写文字\n  cat     从头到尾输出文件。\n  less    在当前窗口里翻页。\n  nano    直接输入文字，^O 写入，^X 退出。\n"
        "  head    读开头几行。\n  tail    读末尾几行。\n"
        "  >       将输出写入文件，替换原文。\n  >>      把输出追加到文件末尾。\n"
        "  |       将左侧输出接到右侧输入。\n  wc -l   数换行符。\n"
        "  grep -F 按原文查找匹配的行。\n\n"
        "查阅\n  man     打开练习手册目录。\n  help    列出支持的命令。\n"
        "  hint    回想当前可以做的练习。\n");

}

static const char *sh_content(int id)
{
    return id == SH_LOG ? journal_snapshot() : sh_files[id].data;
}

static int sh_child(int parent, const char *name) {
    int i;
    for (i = 1; i < sh_count; ++i)
        if (sh_files[i].parent == parent && !strcmp(sh_files[i].name, name)) return i;
    return -1;
}

/* Return an existing node, or -1 and the writable leaf's parent/name,
   or -2 for a broken path. */
struct sh_path { int id, parent; char leaf[SH_NAME]; };
static struct sh_path sh_resolve(const char *path) {
    struct sh_path p = { -2, -1, "" };
    int id = path[0] == '/' ? SH_ROOT : sh_here;
    if (!*path) return p;
    while (*path) {
        const char *start;
        size_t n;
        while (*path == '/') ++path;
        if (!*path) break;
        if (!sh_files[id].directory) return p;
        start = path;
        while (*path && *path != '/') ++path;
        n = (size_t)(path - start);
        if (n >= sizeof p.leaf) return p;
        memcpy(p.leaf, start, n);
        p.leaf[n] = '\0';
        if (!strcmp(p.leaf, ".")) continue;
        if (!strcmp(p.leaf, "..")) { id = sh_files[id].parent; continue; }
        p.parent = id;
        id = sh_child(id, p.leaf);
        if (id < 0) { if (!*path) p.id = -1; return p; }
        if (*path && !sh_files[id].directory) return p;
    }
    p.id = id;
    return p;
}

enum sh_type { SH_WORD, SH_PIPE, SH_WRITE, SH_APPEND };
struct sh_word { enum sh_type type; char *s; };
struct sh_input { char chars[4096]; struct sh_word v[48]; int n; };

static const char *practice_var(const char *s, size_t *used)
{
    static const char *const keys[] = {"0","PWD","HOME","USER","LOGNAME","HOSTNAME","TERM","LANG","SHELL"};
    for (size_t i=0;i<sizeof keys/sizeof *keys;++i) {
        size_t n=strlen(keys[i]);
        if (strncmp(s,keys[i],n) || (i && (isalnum((unsigned char)s[n]) || s[n]=='_'))) continue;
        *used=n;
        if (!i) return "newbie-shell";
        if (i==1) return shell_cwd();
        if (i==2) return "/workshop";
        if (i==3 || i==4) return style_user;
        if (i==5) return style_host;
        return style_env(keys[i]);
    }
    return NULL;
}
static int sh_lex(const char *s, struct sh_input *in) {
    char *d = in->chars;
    if (strlen(s) > 1024) { problem(ui_english ? "command is too long (maximum 1024 bytes)" : "输入过长。一条命令最多 1024 字节。"); return 0; }
    in->n = 0;
    while (*s) {
        struct sh_word *w;
        char quote = 0;
        if (*s == ' ' || *s == '\t') { ++s; continue; }
        if (in->n == 48) {
            problem(ui_english ? "too many arguments on one line" : "这一行的参数太多。");
            if (guide_enabled)
                note(ui_english ? "If you copied several examples together, enter one command at a time and press Return after each."
                                : "如果一次复制了几行示例，可以一次输入一条命令，每条末尾按一次回车。");
            return 0;
        }
        w = &in->v[in->n++];
        w->type = SH_WORD;
        w->s = d;
        if (*s == '|') { w->type = SH_PIPE; ++s; continue; }
        if (*s == '>') {
            w->type = SH_WRITE; ++s;
            if (*s == '>') { w->type = SH_APPEND; ++s; }
            continue;
        }
        while (*s) {
            char c = *s;
            size_t consumed = 0;
            const char *value = NULL;
            if (c == '$' && quote != 39) {
                value = practice_var(s+1, &consumed);
                if (value) ++consumed;
            } else if (c == '~' && !quote && d == w->s &&
                       (!s[1] || s[1]=='/' || s[1]==' ' || s[1]=='\t')) {
                value = "/workshop"; consumed = 1;
            }
            if (value) {
                size_t len=strlen(value);
                if ((size_t)(d-in->chars)+len+strlen(s+consumed)+50 >= sizeof in->chars) {
                    problem("newbie-shell: expanded command too long"); return 0;
                }
                for (size_t j=0;j<len;) {
                    int cells,k=term_glyph(value+j,len-j,&cells);
                    if (k<0) { *d++='?'; ++j; }
                    else { memcpy(d,value+j,(size_t)k); d+=k; j+=(size_t)k; }
                }
                s+=consumed;
                continue;
            }
            if (!quote && (c == ' ' || c == '\t' || c == '|' || c == '>')) break;
            if (((unsigned char)c < 32 && c != '\t') || (unsigned char)c == 127) {
                problem(ui_english ? "command contains a control character" : "命令里含有不可显示的控制字符。"); return 0;
            }
            if (!quote && (c == ';' || c == '&' || c == '<')) {
                problem(ui_english ? "unsupported operator: %c" : "未支持的操作符：%c", c);
                if (guide_enabled)
                    note(ui_english ? "Outside quotes, %c is read as an operator. This shell supports |, > and >>. If you meant to print %c as text, press Up and put straight quotes around the phrase containing it."
                                    : "引号外的 %c 会被当作操作符。练习 shell 支持 |、> 和 >>。如果想把 %c 当作文字打印，按 ↑ 调回原行，用一对英文直引号括住包含它的短语。", c, c);
                return 0;
            }
            if (!quote && (c == '\'' || c == '"')) { quote = c; ++s; continue; }
            if (quote && c == quote) { quote = 0; ++s; continue; }
            if (c == '\\' && (!quote || (quote == '"' && (s[1] == '"' || s[1] == '\\')))) {
                if (!*++s) {
                    problem(ui_english ? "missing character after backslash" : "反斜线后缺少要转义的字符。");
                    if (guide_enabled)
                        note(ui_english ? "The final backslash needs a character after it. Press Up to edit the line. If you meant to finish the command there, erase that last backslash and press Return."
                                        : "最后的反斜线还在等它后面的一个字符。按 ↑ 调回这行。如果命令已经写完，退格删掉末尾的反斜线，再按回车。");
                    return 0;
                }
                c = *s;
                if ((unsigned char)c < 32 || (unsigned char)c == 127) {
                    problem(ui_english ? "command contains a control character" : "命令里含有不可显示的控制字符。"); return 0;
                }
            }
            *d++ = c; ++s;
        }
        if (quote) {
            problem(ui_english ? "unterminated quote: %c" : "还有一个引号没有闭合：%c", quote);
            if (guide_enabled)
                note(ui_english ? "The %c opened a group of text. Press Up and put another %c just after the words that belong together. Any filename or redirect outside that group goes after the closing quote. Press Return to retry."
                                : "有个 %c 开启了一组文字。按 ↑ 调回这一行，在想放在一起的那几个词后补一个 %c。属于下一项的文件名或重定向符写在引号外，再按回车。", quote, quote);
            return 0;
        }
        *d++ = '\0';
    }
    return 1;
}

static const char *const sh_commands[] = {
    "uname", "getconf", "sound", "whoami", "hostname",
#ifdef __linux__
    "lscpu",
#else
    "sysctl",
#endif
    "cat", "cd", "clear", "cmp", "cp", "cut", "echo", "exit", "grep", "guide", "head", "help",
    "hint", "history", "less", "logout", "ls", "man", "nano", "pico", "pwd", "reset", "sort", "stty", "tail", "tput", "tty", "uniq", "wc", NULL
};

/* Return a full replacement for the token, including its original directory. */
static const char *completion(const char *token, int at_command, int index)
{
    static char match[1200];
    size_t n = strlen(token);
    if (at_command) {
        for (int i = 0; sh_commands[i]; ++i)
            if (!strncmp(sh_commands[i], token, n) && index-- == 0) return sh_commands[i];
        return NULL;
    }
    const char *slash = strrchr(token, '/');
    size_t prefix = slash ? (size_t)(slash + 1 - token) : 0;
    int dir = sh_here;
    if (prefix) {
        if (prefix >= sizeof match) return NULL;
        memcpy(match, token, prefix);
        match[prefix] = 0;
        dir = sh_resolve(match).id;
    }
    for (int i = 1; i < sh_count; ++i) {
        const struct sh_file *f = &sh_files[i];
        if (f->parent != dir || (f->name[0] == '.' && token[prefix] != '.') ||
            strncmp(f->name, token + prefix, n - prefix)) continue;
        if (index-- == 0) {
            snprintf(match, sizeof match, "%.*s%s%s", (int)prefix, token, f->name, f->directory ? "/" : "");
            return match;
        }
    }
    return NULL;
}

static void sh_quote(char *dst, const char *word)
{
    if (*word && strspn(word, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./-") == strlen(word)) {
        strcpy(dst, word);
        return;
    }
    *dst++ = '\'';
    for (const char *s = word; *s; ++s) {
        if (*s == '\'') { memcpy(dst, "'\\''", 4); dst += 4; }
        else *dst++ = *s;
    }
    *dst++ = '\'';
    *dst = 0;
}

struct chapter { const char *name, *purpose, *example, *reading, *aside; };
static const struct chapter handbook[] = {
    [T_PWD] = {
        "从提示符开始 · pwd",
        "终端是接收键盘输入、显示文字的窗口，shell 是在里面解释命令的程序。它已经打印了一段文字，末尾常见 $ 或 %，光标停在后面。这段文字叫提示符。阅读手册时先按小写 q 回到那里，再输入下面三个小写字母。",
        "pwd",
        "按一下 Return（有些键盘标作 Enter 或回车）。pwd 的意思是“显示工作目录”，相当于看看文件窗口的地址栏。刚开始会得到 /workshop。下一行的新提示符表示这次命令已结束，轮到你输入。",
        "提示符已经在屏幕上，示例也省去了它。手册里每一行命令都要单独输入并按一次回车。若打成了 pww，可以在回车前用退格键改字；已经执行了也可以在新提示符后重新输入 pwd。"
    },
    [T_LS] = {
        "看看这里有什么 · ls",
        "先列出工作目录的内容，再查看指定目录。命令名 ls 是小写字母 l 和 s。第二行先输入 ls，按一次空格，再写 /workshop。这一段附加信息叫参数，它告诉 ls 要看哪里。",
        "ls\nls /workshop",
        "新会话里，两次都能看到 notes 和 readme.txt。第一行查看当前位置，第二行查看给定的路径。文件名可能排成几列；颜色和列数随终端设置而变。",
        "想知道哪个名字是目录，可以输入下一行。-p 是选项，会给目录名加上 /。如果刚才提示找不到命令 ls/workshop，请在 ls 和路径之间补一个空格。\nls -p /workshop"
    },
    [T_CD] = {
        "进入笔记目录 · cd",
        "要像在文件管理器里打开 notes 一样工作，可以让 shell 把这里设为新的工作目录。先到工作台，再从它下面进入 notes。每一行都是一条命令，等提示符回来再输入下一行。",
        "cd /workshop\ncd notes\npwd",
        "两次 cd 成功时通常没有输出。第三行会显示 /workshop/notes。现在一个简短的文件名就能指向这个目录里的项目。输入 ls 可以看看。",
        "如果提示没有这个目录，先用 pwd 看出发点。从 /workshop 开始时，输入 cd、一个空格和 no，再按 Tab，可把名称补成 notes/。看到完整名称再按回车。"
    },
    [T_UP] = {
        "回到上一层 · ..",
        "文件夹一层套一层。路径里的两个英文句点 .. 表示当前目录的上一层。把它交给 cd，就像在文件窗口点“向上”。",
        "cd /workshop/notes\ncd ..\npwd",
        "第二行把工作位置从 notes 改到了 /workshop，第三行会印出这个路径。ls 会再次列出 notes 和 readme.txt。它们仍在原来的地方。",
        "把 cd.. 连写会被理解为一个命令名。用 ↑ 可以把先前敲过的命令调回输入行，按 ← 和 → 移动光标，在 cd 后插入空格，再按回车。向下键可以翻回较新的命令。"
    },
    [T_ABS] = {
        "从任何地方找文件 · 绝对路径",
        "开头的 / 表示从根目录出发，后面的 / 隔开各级名称。无论提示符现在显示哪里，/workshop/notes 都指向同一个目录。单独的 . 表示当前位置。",
        "cd /workshop/notes\nls .\nls /workshop/notes",
        "两个清单应列出相同的文件。第二行从当前位置寻找，第三行给出完整地址。如果路径开头少了 /，shell 会从当前目录开始找其中的 workshop。",
        "在 notes 中也可以列出上一层的 readme.txt。这里的 .. 只帮助 ls 找文件；随后再问一次 pwd，工作目录仍在 notes。\nls ../readme.txt\npwd"
    },
    [T_DETAIL] = {
        "读懂清单上的属性 · ls -la",
        "普通列表只有名称。给 ls 加 -l 看长列表，再加 -a 把以点开头的名字也列出来。短选项可以合写在一个短横线后，l 是小写字母。",
        "ls -l /workshop/notes\nls -la /workshop/notes",
        "第二个列表中找找 .format，它是这里的格式说明。每行开头的 d 表示目录，- 表示普通文件；其后的 r、w、x 描述读、写、执行权限。日期前面的数是大小，普通文件按字节计。",
        "选一行比较两次列出的属性，再找找 . 和 .. 两个目录。如果看不到隐藏项，可以按 ↑ 调回第二条命令，检查 a 是否和 l 一同写在短横线后面。"
    },
    [T_MAN] = {
        "查一条命令怎么用 · man",
        "这个练习 shell 的 man 会打开操作手册。要专门看 ls，把命令名作为参数传给 man。读取手册时，键盘交给了占用前台的阅读器。",
        "man ls",
        "看到阅读页后，按 ↓ 移一行，按空格翻一页，按小写 q 退出阅读器。回到提示符后，再输入下面的命令试刚学的选项。如果阅读页已直接印到屏幕并出现提示符，可直接继续。",
        "单独输入 man 会打开目录，用 ↑ 或 ↓ 选择章节，按回车打开，按 ← 返回目录。help ls 在提示符上给出简短用法。多数前台命令可以用 Ctrl-C 中断：按住 Control，轻按 C，再一起松开。\nls -p /workshop"
    },
    [T_CAT] = {
        "把一份备忘读到屏幕上 · cat",
        "想知道 index.txt 里写了什么，可以把文字直接打印到终端。cat 读入文件，把内容送往它的标准输出；这里默认显示在窗口中。命令、空格、文件名三个部分依次输入。",
        "cat /workshop/notes/index.txt",
        "找找从 08:40 开始的第一条备忘，再确定午餐记在几点。输出结束后会回到提示符。窗口太窄时一条备忘可能占两行屏幕，文件里的换行仍在原处。",
        "若出现“没有这个文件”，可以用下面的清单核对文件名中的点和 .txt 后缀。练习盘的 session.log 会保留最近运行的命令及其文字输出，之后还可以查到这些时间。\nls /workshop/notes"
    },
    [T_LESS] = {
        "翻阅比窗口更长的文字 · less",
        "keys.txt 收录了按键和命令的速查表。让 less 打开它，可以在同一窗口来回翻页。先回到提示符执行这一行。",
        "less /workshop/notes/keys.txt",
        "按空格往后翻一页，按 b 往前翻一页。想找 Tab 的说明，依次按 /、输入 Tab、按回车。按小写 n 看下一处匹配，按 q 回到 shell。",
        "阅读器在前台时，输入一个字母就可能触发动作。q 单按即可，不需要回车。如果终端已经显示了提示符，说明阅读已结束。可以用 ↑ 调回刚才的 less 命令再开一次。"
    },
    [T_HEAD] = {
        "先读开头两条 · head",
        "一份文件可能很长。head 后加 -n 和行数可以只取开头的一部分。下面有四项，分别是命令、选项、行数、文件名，用空格隔开。",
        "head -n 2 /workshop/notes/index.txt",
        "你会看到 08:40 和 12:15 开头的两条。这里显示几行由数字 2 决定。输入同一路径的 cat 命令仍能读到第三条。省略 -n 和数字时，head 最多显示十行。",
        "试着把数量改成 1。若提示 -n 需要行数，检查数字是否在文件名前面，并确认使用的是半角短横线。\nhead -n 1 /workshop/notes/index.txt"
    },
    [T_TAIL] = {
        "找最后写下的一条 · tail",
        "每天追加的笔记、程序写下的日志，都适合从末尾查。tail 接受和 head 相同的 -n 选项。先看看那份备忘里最晚的安排。",
        "tail -n 1 /workshop/notes/index.txt",
        "这里会看到 18:30 开头的备忘。数量改为 2，就会保留最后两条，并按它们在文件里的先后顺序输出。用 ↑ 调回原命令即可修改。",
        "也可以用相同手法看练习盘的会话记录。下面的 4 指最近四行记录，其中可能既有带提示符的命令，也有它打印的文字。\ntail -n 4 /workshop/notes/session.log"
    },
    [T_CP] = {
        "准备一份可以改写的草稿 · cp",
        "原始备忘可供反复查阅。cp 会照着原稿制作副本。第一行先确定位置，第二行在 cp 后依次放来源文件和副本的名字。第一次练习可用 draft.txt。",
        "cd /workshop/notes\ncp index.txt draft.txt\nls",
        "复制成功通常只会重新出现提示符。用 ls 能同时找到 index.txt 和 draft.txt。后面的写作练习使用这份可写副本。",
        "若你已有一份想保留的 draft.txt，请给副本换名，并在后面的例子里沿用。对已有可写文件再执行 cp 会替换它的内容。带空格的名字要把整个名字放在一对英文引号中，例如 'my draft.txt'。"
    },
    [T_CMP] = {
        "检查副本和原稿是否相同 · cmp",
        "相同的大小不能说明两个文件内容完全相同。cmp 会从头逐字节比对。如果刚做过副本，下面的命令可以核对它和原稿。",
        "cd /workshop/notes\ncmp index.txt draft.txt",
        "对于刚复制的文件，cmp 会直接返回提示符。这次安静正是你要找的结果。以后改了草稿，再执行同一条命令，它会指出首处差异的位置，或者报告较短的一份已经读到末尾。",
        "如果提示找不到 draft.txt，输入 ls 查你给副本起的名字。尚未制作副本时，先回到 cp 这一节。同名的旧草稿可能已有修改，请先读一眼再决定是否重做。"
    },
    [T_NANO] = {
        "编辑并保存一份草稿 · nano",
        "nano 会把练习文件的文字放进可编辑的缓冲区。先看文件名，确认打开的是你的草稿。按过保存键以后，其他命令才能读到刚键入的修改。",
        "nano /workshop/notes/draft.txt",
        "光标起初在文首，可以直接输入 Call Sam，然后按回车，让这条新备忘独占第一行。按住 Control 并轻按字母 O（不是数字 0），松开两键；出现文件名后按回车确认。再按住 Control 轻按 X 退出。回到提示符执行下面的读取命令，第一行应是 Call Sam。",
        "屏幕底部 ^O 表示 Ctrl-O，^X 表示 Ctrl-X；^ 代表按住 Control，不用打出 ^。写出文件时会显示目标名，请核对后确认。原始 index.txt 只读，可以退出后打开草稿。自选了草稿名，就替换路径的最后一段。\nhead -n 1 /workshop/notes/draft.txt"
    },
    [T_WRITE] = {
        "把输出存进文件 · >",
        "先让 echo 把一句话显示出来，再让 shell 将同一句话存进文件。单个 > 表示写入，文件不存在会创建，已存在则替换原来的内容。选一个可以用于练习的名字。",
        "cd /workshop/notes\necho 'first note'\necho 'first note' > memo.txt\ncat memo.txt",
        "第一次 echo 后看到 first note；第二次 echo 后直接回到提示符。此时输出写在 memo.txt 中，最后的 cat 会把它读回来。两边的英文直引号把含空格的短语组成一个参数。",
        "如果 memo.txt 已有想保留的内容，在两条涉及它的命令中都改用新名字。引号不配对会显示语法错误，可以按 ↑ 调回那一行，在短语另一头补上相同的引号。"
    },
    [T_APPEND] = {
        "在末尾再添一条 · >>",
        "已经有了草稿，接下来要保留里面写过的文字。连续两个 > 会把 echo 的输出接到文件末尾。可以把引号里的 coffee break 换成自己记得住的一句话。",
        "cd /workshop/notes\necho 'coffee break' >> draft.txt\ntail -n 1 draft.txt",
        "第二行会安静地完成写入。第三行显示你刚写的整句话；再用 cat draft.txt 可以看到原来的备忘也在。每再执行一次 echo，就会再追加一行。",
        "如果 tail 读到的是其他文字，先用 pwd 和 ls 核对目录和草稿名。检查两个 > 紧挨着，原稿与草稿拼写不同。要再次查看，只重做 tail 那一行。"
    },
    [T_GREP] = {
        "用一个词找回整条备忘 · grep",
        "记得备忘中的一个词就可以找回整行。grep 后的 -F 表示按原文匹配。搜索词在前，文件路径在后。如果前面写的是自己的短句，把 coffee 换成短句中的一个词。",
        "grep -F 'coffee' /workshop/notes/draft.txt",
        "若草稿里有 coffee break，即使只找 coffee，也会显示完整的 coffee break 一行。同一词出现在多行，就会有多个结果。没有匹配时，提示符直接回来。",
        "结果为空可以先用 cat 查看草稿，核对大小写和空格。想找完整短语，可以照下面写。英文直引号把两个词作为同一个查询交给 grep。\ngrep -F 'coffee break' /workshop/notes/draft.txt"
    },
    [T_PIPE] = {
        "把输出交给下一条命令 · 管道",
        "先单独看 cat 的结果，再让 head 读取同一份结果。中间的竖线 | 称为管道，它把左侧命令的标准输出接到右侧命令的标准输入。第二个例子整体是一行，最后才按回车。",
        "cat /workshop/notes/index.txt\ncat /workshop/notes/index.txt | head -n 1",
        "第一次会看到三条备忘，第二次只剩 08:40 开头的一条。head 后面可以省略文件名，因为要读的文字正从左边传来。末尾工具的结果才显示在屏幕上。",
        "如果右侧提示缺少输入，看看竖线和左右两条命令是否确实在同一行。| 是英文半角竖线。换个问题，改用 grep 找有午餐的一条。\ncat /workshop/notes/index.txt | grep -F '午餐'"
    },
    [T_CUT] = {
        "从时间中抽出小时 · cut",
        "三条备忘都以“小时:分钟”开头。如果把英文冒号看作一条分界线，要的小时就是左边的第一栏。cut 的 -d 指定分隔符，-f 指定栏号，第一栏编号为 1。",
        "cut -d : -f 1 /workshop/notes/index.txt",
        "输出依次是 08、12、18。把 1 改成 2，会得到冒号右边的分钟和备忘正文。文件里的完整行仍然可以用 cat 阅读。",
        "如果每行原样出现，检查分隔符是不是时间中实际使用的英文冒号。一行里没有这个分隔符时，cut 默认让整行通过；加 -s 可略过这类行。\ncut -s -d : -f 2 /workshop/notes/index.txt"
    },
    [T_WC] = {
        "数一数记录 · wc",
        "如果一条备忘占文件里的一行，只需统计换行符就能知道有多少条。wc -l 的 l 是小写字母。先统计整份文件，再把查到的午餐记录交给 wc。",
        "wc -l /workshop/notes/index.txt\ngrep -F '午餐' /workshop/notes/index.txt | wc -l",
        "第一行会得到 3 和文件路径。第二行会得到 1；这次 wc 的输入来自管道，结果没有文件名。在这个文件中，每条记录的末尾都有一个换行符。",
        "将 -l 换成 -c 会得到字节数。英文、汉字和带重音字母在 UTF-8 下所用的字节数可能不同。若匹配行数为 0，可以先单独运行管道左边的 grep 检查搜索词。"
    },
    [T_SORT] = {
        "给标签排个顺序 · sort",
        "tags.txt 中混合存放了工作、家庭和阅读标签。先看看它们原有的排列，再让 sort 把每个标签按整行文字排序。这里用小写英文标签便于对照。",
        "cat /workshop/notes/tags.txt\nsort /workshop/notes/tags.txt",
        "第一份清单从 work 开始。排过序后，相同的词挨在一起，开头会是两行 home。再运行 cat，仍会看到原先的次序。",
        "如果想单独保存排序结果，给 > 右侧指定一个新的文件名，再读取它。输入和输出要用两个路径。\nsort /workshop/notes/tags.txt > /workshop/notes/sorted.txt"
    },
    [T_UNIQ] = {
        "合并紧挨着的重复标签 · uniq",
        "uniq 从上到下比较相邻的行。先对未排序的清单试一次，再把排序后的结果交给 uniq，这样原来散在各处的同一个标签也会集中在一起。",
        "uniq /workshop/notes/tags.txt\nsort /workshop/notes/tags.txt | uniq -c",
        "第一次，末尾两个相邻的 read 合为一个，分散的 work 仍出现两次。第二次，-c 在每组旁写出次数：home 两次、read 三次、work 两次。相加应是七行。",
        "如果同一标签仍出现在不同组，先单独运行管道左侧的 sort 看输入顺序。也可以用下面的命令对照原文件的总行数。\nwc -l /workshop/notes/tags.txt"
    },
    [T_SYSTEM] = {
        "识别系统和机器 · uname",
        "下载软件时，经常需要知道操作系统和机器架构。uname 用 -s 显示内核名称，用 -m 显示机器架构。它在这里查询实际运行练习的主机。",
        "uname -s\nuname -m\nuname -sm",
        "第三行把前两个查询合在一起。第一项可能是 Darwin、Linux 或 FreeBSD；第二项随机器而异。通过 SSH 使用终端时，这些值描述远端运行程序的主机。",
        "如果要查的是内核发行版本，换用 -r。它是一个不同的字段，例如 Darwin 的内核版本号与 macOS 产品版本号采用不同的编号。\nuname -r"
    },
    [T_MACHINE] = {
        "查询有单位的机器参数 · getconf",
        "系统以页作为管理内存的一种单位。getconf 后写配置项的名称，询问当前系统。PAGESIZE 用大写字母连写，getconf 和名称之间留一个空格。",
        "getconf PAGESIZE\ngetconf ARG_MAX",
        "第一个数是每页多少字节，第二个值是启动程序时参数及环境大小的上限。不同机器给出的数可以不同。若配置项拼错，可用 ↑ 调回并核对下划线和大小写。",
#ifdef __linux__
        "想了解处理器，可以用本机的 lscpu 查看架构等字段。如果当前系统没有安装这个工具，可运行 uname -m 查看架构。管道在这里只保留八行。\nlscpu | head -n 8"
#else
        "在 macOS 或 BSD 上，sysctl 可以读取具体的系统参数。下面的 hw.ncpu 查询处理器数量，-n 只打印值。可用的键名依系统而异。\nsysctl -n hw.ncpu"
#endif
    },
    [T_HISTORY] = {
        "找回并修改用过的命令 · history",
        "shell 会记住你在提示符后提交过的整行命令。先印一条容易辨认的文字，再只看最近五条历史。这里的编号可以帮助你认出录入顺序。",
        "echo 'desk check'\nhistory | tail -n 5",
        "能找到 echo 命令连同它的参数。history 记录输入的命令行，desk check 作为输出的那一行不会另列其中。提示符出现后按 ↑，可以把上一条命令调回待编辑的输入行。",
        "想把 5 改成 3，可以在调回命令后用退格删掉末尾的 5，键入 3，再按回车。若翻过了想要的命令，用 ↓ 往近处翻；选中命令并不会自动执行。"
    },
    [T_LOG] = {
        "找回命令当时的输出 · session.log",
        "要查某条命令究竟显示了什么，可以看这次练习的 notes/session.log，里面同时记下了最近提交的命令和它们的文字输出。先读日志末尾，再在提示符印一句容易辨认的话，然后读第二次。",
        "tail -n 4 /workshop/notes/session.log\necho '窗边的便签'\ntail -n 5 /workshop/notes/session.log",
        "在第二次读取的几行里找“窗边的便签”。一行带着提示符、echo 以及你写的引号，下一行是 echo 实际打印的五个字。每次读取的是 tail 开始工作时的快照，因此里面也能出现本次 tail 命令本身。",
        "如果之前运行过同一条命令，日志中就可能有多份。用精确短语可以缩小范围。如果你写了自己的便签，可以取其中几个字来找。\ngrep -F '窗边的便签' /workshop/notes/session.log"
    },
    [T_FOLLOW] = {
        "持续查看日志 · tail -f",
        "单独运行 tail，读到的是执行那一刻文件末尾已有的内容。如果想让窗口继续显示后来写入的行，可以加 -f。这是持续运行的前台命令。刚才看过这份日志，现在从它的最后三行开始读。",
        "tail -n 3 -f /workshop/notes/session.log",
        "最先出现的是已有的末尾几行。可以从中认出上次读取时留下的一条记录。随后 tail 继续等新增内容；暂时没有新行时，光标会停在那里。",
        "如果只想偶尔查看一次，沿用前面的单次读取写法。去掉 -f 后每次读完都会返回提示符，可以继续输入别的命令。\ntail -n 3 /workshop/notes/session.log"
    },
    [T_COUNT] = {
        "查看终端的尺寸与设备 · tty",
        "终端以字符格排字，窗口宽度会决定一行能排多少格。一个程序可以询问终端的设备名和当前大小。分别执行下面几行。",
        "tty\nstty size\ntput cols\ntput lines",
        "tty 的结果通常是 /dev/ 下的设备名。stty size 的第一个数是行数，第二个数是列数。tput cols 单独给出列数，tput lines 单独给出行数。",
        "拖宽窗口，再运行 stty size，看看哪一项改变了。想把过去的输出移出当前视野，可以在提示符运行 clear；工作目录和练习文件仍可继续使用。"
    },
    [T_COUNT + 1] = {
        "选择终端的提示音 · sound",
        "终端能用声音或视觉铃提示事件。这个练习的 sound 命令可以查看或选择路由。普通启动默认安静，使用 --bell 启动时例外。",
        "sound status",
        "off 表示已关闭。terminal BEL 表示交给终端处理响铃，远程连接时由客户端终端决定怎么提示。若已选本机音效，也能在这里看到相应的路由名称。",
        "若想启用自动选择，运行 sound on；要指定终端铃，用 sound bell。切换设置时会打印状态，是否实际发声还取决于终端和系统静音设置。想恢复安静可运行下面一行。\nsound off"
    },
};
static int lesson_count(void) { return (int)(sizeof handbook / sizeof handbook[0]); }
static const struct chapter handbook_en[] = {
    [T_PWD] = {
        "Read the prompt · pwd",
        "The terminal is the window that displays text and receives keystrokes. The shell inside it interprets the commands you type. It has already printed a prompt, often ending in $ or %. Your cursor sits after it. If you are reading this in the handbook, press lowercase q to return to the prompt, then type the three lowercase letters below.",
        "pwd",
        "Press Return (also called Enter). pwd means “print working directory.” Like the address bar in a file browser, its answer tells you where you are. A new session starts in /workshop. The next prompt means the command has finished and the shell is ready for another line.",
        "All examples leave out the prompt. Type one example line at a time and press Return after each. If you type pww by mistake, Backspace lets you correct it before pressing Return. If you already ran it, you can type pwd at the next prompt."
    },
    [T_LS] = {
        "See what is in a directory · ls",
        "List the current directory, then ask for a particular one. The name ls is two lowercase letters, L and S. On the second line, type ls, press Space once, then type /workshop. That extra piece, called an argument, tells ls where to look.",
        "ls\nls /workshop",
        "In a new session, both lists include notes and readme.txt. The first command uses your current location. The second uses the path you supplied. The names may be arranged in columns depending on the width of your window.",
        "To tell which entry is a directory, try the line below. The -p option adds a trailing slash to directory names. If you got an error about a command named ls/workshop, add the missing space between ls and the path.\nls -p /workshop"
    },
    [T_CD] = {
        "Work inside the notes directory · cd",
        "Opening a folder in a file browser changes which items you can see there. With the shell, cd changes the starting point for looking up names. Start in the workshop, enter its notes directory, then check your location. Run each line separately.",
        "cd /workshop\ncd notes\npwd",
        "A successful cd usually prints nothing. The third command prints /workshop/notes. A short filename now refers to an item inside notes. Try ls at this prompt to see what is there.",
        "If cd reports that it cannot find the directory, run pwd to check where you started. From /workshop, type cd, a space and no, then press Tab to complete notes/. Press Return when you have the full name."
    },
    [T_UP] = {
        "Go up one level · ..",
        "Directories can sit inside other directories. Two ordinary periods together, .., stand for the parent of the current directory. Passing .. to cd works like the Up button in a file browser.",
        "cd /workshop/notes\ncd ..\npwd",
        "The second command takes you from notes back to /workshop. The third prints that path. If you run ls again, notes and readme.txt are still there. Only your working location has changed.",
        "If you typed cd.., the shell looked for a command with that whole name. Press Up to recall an earlier line, then use Left and Right to position the cursor and insert a space after cd. Press Return to run the corrected line. Down moves toward newer entries."
    },
    [T_ABS] = {
        "Find the same file from anywhere · absolute paths",
        "A leading slash means “start at the root directory.” Further slashes separate the names along the way. /workshop/notes always identifies the notes directory regardless of the starting point. A single dot means “here.”",
        "cd /workshop/notes\nls .\nls /workshop/notes",
        "Both listings should name the same files. One uses the current directory and one gives the whole address. If you omit the leading slash from a full path, the shell will start looking for workshop inside your current directory.",
        "From notes you can also ask for the readme file in the parent directory. Here .. helps ls locate the file. Check with pwd afterward and you will still be in notes.\nls ../readme.txt\npwd"
    },
    [T_DETAIL] = {
        "Read a detailed listing · ls -la",
        "Plain ls gives you names. Add -l for a long listing and -a to include names beginning with a dot. Short options can share one dash. The letter in -l is a lowercase L.",
        "ls -l /workshop/notes\nls -la /workshop/notes",
        "Find .format in the second list. It records how the notes are encoded. At the start of each row, d means directory and - means ordinary file. The following r, w and x positions describe read, write and execute permissions. For a regular file, the size before the date is its length in bytes.",
        "Pick a name that appears in both lists and compare its details. Then find the . and .. entries. If the dot names are missing, press Up to recall the second command and check that both a and l follow the dash."
    },
    [T_MAN] = {
        "Look up a command · man",
        "The man command in this practice shell opens its handbook. Give it a command name to go directly to that topic. While a reader is in the foreground, the keys you press go to the reader.",
        "man ls",
        "On the page, press Down to move a line, Space to turn a page, and lowercase q to leave the reader. Back at the prompt, try the option below. If the page was printed and the prompt is already visible, you can enter your command right away.",
        "To browse the contents, run man on its own. Choose a topic with Up or Down, press Return to open it, and press Left to go back to the contents. help ls gives a short explanation at the prompt. To interrupt most running foreground commands, hold Control, tap C, then release both keys.\nls -p /workshop"
    },
    [T_CAT] = {
        "Read a short note · cat",
        "To see what is inside index.txt, ask cat to print the text. It reads a file and sends the contents to its standard output, which normally appears in your terminal. Type the command, one space and the filename.",
        "cat /workshop/notes/index.txt",
        "Find the first reminder beginning at 08:40, then look for the time of lunch. Once the text has been printed, the prompt returns. A long line may wrap in a narrow window while still being one line in the file.",
        "If the file cannot be found, list the directory below and check the dot and the .txt ending in its name. The practice session keeps a recent record of commands and their text output in session.log, so you can look these times up again later.\nls /workshop/notes"
    },
    [T_LESS] = {
        "Page through a longer file · less",
        "The file keys.txt is a desk reference for keys and commands. Open it with less to visit different parts of the text in the same window. Enter this command at the shell prompt.",
        "less /workshop/notes/keys.txt",
        "Press Space to move forward a page or b to move back. To find the entry for Tab, press /, type Tab and press Return. Lowercase n finds the next occurrence. Press lowercase q to return to the shell.",
        "A single key can perform an action while the reader is open. The q key works immediately. If you see the shell prompt already, the reader has finished. Use Up to recall the less command if you want to open it again."
    },
    [T_HEAD] = {
        "Read the first two entries · head",
        "With a long file, a sample from the start is often enough to see how it is arranged. The -n option to head takes a line count. Enter the four pieces below with a space between each one.",
        "head -n 2 /workshop/notes/index.txt",
        "You should see the 08:40 and 12:15 entries. The number 2 controls how much head prints. A later cat of the same file still shows the third entry. With no count, head prints up to ten lines.",
        "Try a count of one. If head says -n needs a count, check that the number comes before the filename and that you used a plain dash before n.\nhead -n 1 /workshop/notes/index.txt"
    },
    [T_TAIL] = {
        "Find the most recent entry · tail",
        "Daily notes and program logs often grow at the bottom. tail uses the same -n option as head but counts from the end. Start with the latest appointment in the reminders file.",
        "tail -n 1 /workshop/notes/index.txt",
        "The result begins with 18:30. Change the count to 2 and you will get the last two entries in their original order. You can press Up to bring the command back and edit the number.",
        "Try the same operation on this session's log. Here 4 requests the latest four recorded lines, which can include a command with its prompt and text produced by a command.\ntail -n 4 /workshop/notes/session.log"
    },
    [T_CP] = {
        "Make an editable draft · cp",
        "Keep the supplied reminders as a reference and make a working copy with cp. First choose the notes directory. Then give cp two arguments in order, the file to read and the name for its copy. Use draft.txt for a first draft.",
        "cd /workshop/notes\ncp index.txt draft.txt\nls",
        "A successful copy generally just brings back the prompt. The listing should now include both index.txt and draft.txt. The writing exercises use this editable copy.",
        "If you already have work to keep in draft.txt, choose a fresh name and use it in the later examples too. Copying onto an existing writable file replaces its contents. To include a space in a name, put the entire name inside straight quotes, for example 'my draft.txt'."
    },
    [T_CMP] = {
        "Compare a draft with its original · cmp",
        "Two files can be the same size and still say different things. cmp compares their bytes in order. If you have just made the working copy, compare it with the original reminders now.",
        "cd /workshop/notes\ncmp index.txt draft.txt",
        "An unchanged copy should give you a new prompt and no message. That is a successful comparison. Repeat it after editing the copy and it will identify the first difference or report that the shorter file reached its end, abbreviated EOF.",
        "If draft.txt cannot be found, use ls to check the name you gave your copy. To make your first one, see the cp page. If a draft already contains edits, read it before deciding whether to copy over it."
    },
    [T_NANO] = {
        "Edit and save a draft · nano",
        "nano opens the text in an editing buffer. Check the filename at the top to make sure you have your working draft. Changes become available to other commands once you write the buffer to the file.",
        "nano /workshop/notes/draft.txt",
        "The cursor starts at the beginning. Type Call Sam directly, then press Return to put the reminder on its own line. Hold Control and tap the letter O (as in “open”), then release both. At the filename prompt press Return to confirm. Hold Control and tap X to leave. Back at the shell, use the command below to check that the first line reads Call Sam.",
        "The footer uses ^O for Ctrl-O and ^X for Ctrl-X. The caret stands for holding Control. You do not need to type a caret or press Shift. Check the destination name when you save. The supplied index.txt is read-only. If you made a draft under another name, use it in both paths.\nhead -n 1 /workshop/notes/draft.txt"
    },
    [T_WRITE] = {
        "Save output in a file · >",
        "First use echo to print a phrase. Then direct the same output into a file. One > creates the destination if it is new and replaces its contents if it exists. Choose a name you can use for practice.",
        "cd /workshop/notes\necho 'first note'\necho 'first note' > memo.txt\ncat memo.txt",
        "The first echo prints first note. After the second echo the prompt simply returns, because its output went to memo.txt. The final cat reads it back. The two straight single quotes keep the words with a space together as one argument.",
        "If memo.txt already holds something you want to keep, choose a new name in both commands that use it. If the shell reports an unmatched quote, press Up and put the same kind of straight quote at each end of the phrase."
    },
    [T_APPEND] = {
        "Add one more line · >>",
        "To add a reminder while keeping the earlier entries, put two adjacent > characters before the destination. You can replace coffee break inside the quotes with something you will recognize later.",
        "cd /workshop/notes\necho 'coffee break' >> draft.txt\ntail -n 1 draft.txt",
        "The second command completes quietly. The third should print exactly the line you just added. A cat of draft.txt will also show the earlier reminders. Running the echo again adds a second copy of the line.",
        "If tail shows something unexpected, check the directory with pwd and the draft name with ls. Keep the two > characters together. To look at the result again without adding another reminder, repeat just the tail command."
    },
    [T_GREP] = {
        "Find a whole reminder using one word · grep",
        "If you remember one word of a note, grep can find its whole line. The -F option looks for the literal text. Give the search text first and the file second. If you wrote a reminder of your own, replace coffee with a word from it.",
        "grep -F 'coffee' /workshop/notes/draft.txt",
        "If your note was coffee break, searching for coffee prints the whole line coffee break. If several lines contain the word, each is printed. With no matching line, the prompt returns quietly.",
        "An empty result is a good reason to read the draft with cat and check the spelling, spaces and letter case. To search for a complete phrase, keep both words inside one pair of straight quotes.\ngrep -F 'coffee break' /workshop/notes/draft.txt"
    },
    [T_PIPE] = {
        "Give one command the output of another · pipes",
        "First read the output of cat by itself. Then let head read that same output. The vertical bar | is a pipe. It connects the standard output on the left to the standard input on the right. Enter the entire second example as one line before pressing Return.",
        "cat /workshop/notes/index.txt\ncat /workshop/notes/index.txt | head -n 1",
        "The first command prints all three reminders. The second prints only the one beginning at 08:40. head needs no filename here because its input comes from cat. The result of the last command is what reaches the terminal.",
        "If the command on the right reports missing input, check that the bar and both commands are on one line. Try a different question by asking grep to find lunch in that same text.\ncat /workshop/notes/index.txt | grep -F 'lunch'"
    },
    [T_CUT] = {
        "Pick the hour out of a time · cut",
        "Each reminder starts with an hour, a colon and some minutes. To read the hours, treat the colon as a divider and take the first field. The -d option names the delimiter and -f gives the field number, starting at 1.",
        "cut -d : -f 1 /workshop/notes/index.txt",
        "You should see 08, 12 and 18 on separate lines. Change the field number to 2 to see the minutes and the remainder of each note. Use cat whenever you want to read the full lines again.",
        "If you get whole lines back, compare your delimiter with the actual punctuation in the file. A line with no delimiter passes through intact by default. Add -s to omit such lines.\ncut -s -d : -f 2 /workshop/notes/index.txt"
    },
    [T_WC] = {
        "Count matching records · wc",
        "If every reminder ends with a newline, the number of newlines gives the number of records. The letter in wc -l is a lowercase L. First count the complete file, then pass just the lunch records to wc.",
        "wc -l /workshop/notes/index.txt\ngrep -F 'lunch' /workshop/notes/index.txt | wc -l",
        "The first result gives 3 and the path to the file. The second gives 1. This time wc got its input from the pipe, so its result has no filename. Every entry in this particular file ends with a newline.",
        "Use -c in place of -l to count bytes. In UTF-8, the accented é in café takes more bytes than an ordinary e. If the matching line count is zero, run the grep on its own to check what it selected."
    },
    [T_SORT] = {
        "Put labels in order · sort",
        "The file tags.txt contains labels for work, home and reading in the order they were entered. Look at that order, then use sort to arrange the lines by their text. The labels use lowercase letters so their order is easy to check by eye.",
        "cat /workshop/notes/tags.txt\nsort /workshop/notes/tags.txt",
        "The first listing starts with work. In the sorted output equal labels are next to one another, beginning with two home lines. Run cat again to see the file in its original order.",
        "To keep the sorted result, give > a fresh destination name and read that file afterward. Give the input and the output different paths.\nsort /workshop/notes/tags.txt > /workshop/notes/sorted.txt"
    },
    [T_UNIQ] = {
        "Count adjacent matches · uniq",
        "uniq compares consecutive lines. Try it once on the list as it stands. Then give it the sorted list, so that entries that used to be far apart are gathered together.",
        "uniq /workshop/notes/tags.txt\nsort /workshop/notes/tags.txt | uniq -c",
        "On the first run, the two adjacent read lines at the end become one, while work still appears twice. On the second run, -c prints a count for each group. Expect 2 for home, 3 for read and 2 for work, seven entries in all.",
        "If the same label shows up in separate groups, run the sort side of the pipeline on its own to inspect the order. The following command lets you check the total against the original file.\nwc -l /workshop/notes/tags.txt"
    },
    [T_SYSTEM] = {
        "Identify the system and machine · uname",
        "Software downloads often ask for a system and a machine architecture. uname -s prints the kernel name, and -m asks for the architecture. These answers come from the host running this practice shell.",
        "uname -s\nuname -m\nuname -sm",
        "The third line combines the two earlier queries. The first field might say Darwin, Linux or FreeBSD. The second depends on your machine. In an SSH session the answers describe the remote host where the command runs.",
        "For the kernel release, choose -r instead. This field has its own numbering scheme. For example, a Darwin kernel release and the macOS product version use different numbers.\nuname -r"
    },
    [T_MACHINE] = {
        "Read a machine setting · getconf",
        "An operating system manages memory in units called pages. Pass a configuration name to getconf to ask for a value on this machine. Write PAGESIZE in uppercase with no spaces in the name, and leave a space after getconf.",
        "getconf PAGESIZE\ngetconf ARG_MAX",
        "The first number is the size of one memory page in bytes. The second value is a limit on the combined size of arguments and environment when starting a program. Different systems can return different values. If a name is rejected, press Up and check its case and underscores.",
#ifdef __linux__
        "On Linux, lscpu describes the processors, including the architecture. If this utility is unavailable, uname -m still gives the architecture. This pipeline selects the first eight lines.\nlscpu | head -n 8"
#else
        "On macOS or BSD, sysctl reads specific system values. Here hw.ncpu asks for a processor count and -n prints just the value. Available keys depend on the host.\nsysctl -n hw.ncpu"
#endif
    },
    [T_HISTORY] = {
        "Recall and edit an earlier command · history",
        "The shell remembers command lines you submitted at its prompt. Print a recognizable phrase, then look at the latest five history entries. The numbers help you see the order in which you entered the commands.",
        "echo 'desk check'\nhistory | tail -n 5",
        "Look for the echo command together with its argument. History keeps the command you entered. The output line desk check gets no entry of its own here. At a fresh prompt, press Up to recall a command for editing.",
        "To request three history entries, recall the pipeline, delete the final 5 with Backspace, type 3 and press Return. If you have gone past the command you wanted, Down takes you toward newer entries. Recalling a command gives you a chance to edit it before it runs."
    },
    [T_LOG] = {
        "Read the result of an earlier command · session.log",
        "When you need to know what a command actually printed, the command name alone is not enough. This practice session records recent commands and their text output in notes/session.log. Compare the end of the log before and after printing a short note.",
        "tail -n 4 /workshop/notes/session.log\necho 'window note'\ntail -n 5 /workshop/notes/session.log",
        "Look for window note in the second reading. One line shows the prompt, echo and the quoted words you typed. The next shows the words on their own, the output of echo. Each tail takes a snapshot when it starts, so you may also see the tail command itself among the entries.",
        "Repeating a command can leave more than one example in the log. You can narrow the results by looking for a phrase you used. If you wrote a different note, use part of its wording below.\ngrep -F 'window note' /workshop/notes/session.log"
    },
    [T_FOLLOW] = {
        "Watch a growing log · tail -f",
        "A single tail reads the lines that are there when you run it. Add -f when you want the window to keep showing lines written afterward. This leaves tail in the foreground. Try the same log you just read, starting with the latest three lines.",
        "tail -n 3 -f /workshop/notes/session.log",
        "The first lines come from the existing end of the log. Look for an entry from the preceding reading. The tail command then waits for more output. If nothing new arrives for a while, the cursor can simply sit there.",
        "If you want an occasional reading, use the earlier one-shot form. Leaving out -f gives you another prompt after each reading.\ntail -n 3 /workshop/notes/session.log"
    },
    [T_COUNT] = {
        "Read the terminal's size and device name · tty",
        "A terminal lays out text in rows and columns of character cells. A program can ask which terminal device it is using and how many cells fit in the window. Run these lines separately.",
        "tty\nstty size\ntput cols\ntput lines",
        "tty usually prints a device name under /dev/. The first number from stty size is the number of rows and the second is the number of columns. tput cols reports the columns on their own. tput lines reports the rows.",
        "Make the window wider and run stty size again to see which number changes. To move old output out of view, use clear at the prompt. Your working directory and practice files are still available afterward."
    },
    [T_COUNT + 1] = {
        "Choose how the terminal signals an event · sound",
        "A terminal can use an audible or visible bell to signal an event. In this practice shell sound lets you inspect or select a sound route. A normal launch starts quiet. Launching with --bell requests the terminal bell.",
        "sound status",
        "off means sound is disabled. A route of terminal BEL sends bell requests to the terminal. With SSH the client terminal decides how to present them. If a local sound route is selected, its name will appear in the status.",
        "Use sound on to select a route automatically, or sound bell to ask the terminal to handle it. Changing a setting prints its status. Whether a tone is heard also depends on the system and terminal settings. To return to quiet operation, run the line below.\nsound off"
    },
};
static const struct chapter *topic(int idx)
{
    return ui_english ? &handbook_en[idx] : &handbook[idx];
}
static const char *topic_name(int idx) { return topic(idx)->name; }
static const char *topic_page(int idx)
{
    static char page[3400];
    const struct chapter *c = topic(idx);
    snprintf(page, sizeof page, ui_english ? "%s\n\nTRY IT\n%s\n\nREAD THE RESULT\n%s\n\nANOTHER WAY TO TRY IT\n%s" : "%s\n\n实际操作\n%s\n\n怎样读结果\n%s\n\n再试一次\n%s", c->purpose, c->example, c->reading, c->aside);
    return page;
}

static void hint_unused_name(char *name, size_t cap, const char *stem)
{
    snprintf(name, cap, "%s.txt", stem);
    for (int i = 2; sh_child(SH_NOTES, name) >= 0; ++i)
        snprintf(name, cap, "%s-%d.txt", stem, i);
}

static const char *hint(void)
{
    static char guide[1800];
    const char *prefix = sh_here == SH_NOTES ? "" : sh_here == SH_HOME ? "notes/" : "/workshop/notes/";
    char cmd[1100], path[SH_PATH + 8], draft[sizeof path * 4 + 3], name[32];
    const char *why, *result;

    if (sh_draft >= 0) {
        const struct sh_file *f = &sh_files[sh_draft];
        if (f->parent != sh_here) snprintf(path, sizeof path, "%s", f->path);
        else snprintf(path, sizeof path, "%s%s", f->name[0] == '-' ? "./" : "", f->name);
    } else snprintf(path, sizeof path, "%sdraft.txt", prefix);
    sh_quote(draft, path);

    switch (lesson) {
    case T_PWD:
        why = ui_english ? "Find your current folder. Type these three letters and press Return."
                         : "先找到当前文件夹。输入下面三个小写字母，按回车。";
        strcpy(cmd, "pwd");
        result = ui_english ? "The line starting with / is the folder’s full address, called its path."
                            : "下一行以 / 开头，给出了文件夹的完整地址，叫作路径。"; break;
    case T_LS:
        why = ui_english ? "List the names inside the workshop folder. The first letter of ls is a lowercase L."
                         : "列出工作目录里的项目。ls 的第一个字母是小写的 L。";
        strcpy(cmd, sh_here == SH_HOME ? "ls" : "ls /workshop");
        result = ui_english ? "Look for notes (a folder) and readme.txt (a file)."
                            : "找到 notes 和 readme.txt。前者是文件夹，后者是文件。"; break;
    case T_CD:
        why = ui_english ? "Enter the notes folder. Leave a space between cd and the folder name."
                         : "像双击文件夹那样进入 notes。在 cd 和目录名中间留一个空格。";
        strcpy(cmd, sh_here == SH_HOME ? "cd notes" : sh_here == SH_ROOT ? "cd workshop/notes" : "cd .");
        result = ui_english ? "A successful cd is quiet. To check where you landed, type pwd and press Return."
                            : "cd 成功时通常没有输出。想确认位置，可以另起一条命令，输入 pwd 并回车。"; break;
    case T_UP:
        why = ui_english ? "Two dots in a path mean the parent folder. Step up one level."
                         : "路径里的两个点 .. 代表上一层目录。试着向上走一层。";
        strcpy(cmd, sh_here == SH_ROOT ? "cd /workshop/notes/.." : "cd ..");
        if (sh_here == SH_HOME)
            result = ui_english ? "The parent of /workshop is /, the top of the directory tree."
                                : "/workshop 的上一层是 /，也就是最顶层的目录。";
        else result = ui_english ? "One level up from notes is /workshop. Use pwd to check."
                                 : "从 notes 向上一层就是 /workshop。可以用 pwd 确认。";
        break;
    case T_ABS:
        why = ui_english ? "Return to the reminders using their folder’s full path. The first / starts at the top."
                         : "用完整路径回到备忘所在的目录。开头的 / 表示从最顶层出发。";
        strcpy(cmd, "cd /workshop/notes");
        result = ui_english ? "From here, the short name index.txt refers to /workshop/notes/index.txt."
                            : "现在只写 index.txt 就能找到 /workshop/notes/index.txt。"; break;
    case T_DETAIL:
        why = ui_english ? "Inspect the notes folder. -l asks for details and -a includes names starting with a dot."
                         : "看看笔记目录的详细清单。-l 显示属性，-a 列出以点开头的名称，两个选项可以合写。";
        snprintf(cmd, sizeof cmd, "ls -la%s", sh_here == SH_NOTES ? "" : " /workshop/notes");
        result = ui_english ? "Find .format on the right. The dash at the far left of its row marks a regular file."
                            : "在右边找到 .format。这一行最左端的短横线表示普通文件。"; break;
    case T_MAN:
        why = ui_english ? "Look up the command you just used. man opens a page you can read at your own pace."
                         : "查一查刚用过的 ls。man 会打开一页可以慢慢翻阅的说明。";
        strcpy(cmd, "man ls");
        if (style_cat) result = ui_english ? "Your pager prints the page here. Look for the next prompt below it."
                                          : "你的分页设置会把说明直接印出来。文字下方会出现新的提示符。";
        else if (style_man_once) result = ui_english ? "A short page may return straight to the prompt. If the reader stays open, Space turns a page and q leaves it."
                                                    : "短页可能直接显示完并回到提示符。若还在阅读画面，空格翻页，小写 q 返回。";
        else result = ui_english ? "Press Down to read another line, Space for a page, then q to return here."
                                 : "按 ↓ 向下读一行，按空格翻一页。读完按小写 q 回到命令行。";
        break;
    case T_CAT:
        why = ui_english ? "Read a short file right here. Give cat the name of the reminders file."
                         : "用 cat 把短文件的正文显示在这里。命令后面写要读的文件名。";
        snprintf(cmd, sizeof cmd, "cat %sindex.txt", prefix);
        result = ui_english ? "There are three reminders. The one about returning library books starts at 08:40."
                            : "这里有三条备忘。第一条是 08:40 归还图书。"; break;
    case T_LESS:
        why = ui_english ? "Open the keyboard reference in less to read one screen at a time."
                         : "用 less 打开按键速查表，按屏阅读长文件。";
        snprintf(cmd, sizeof cmd, "less %skeys.txt", prefix);
        if (style_less_once) result = ui_english ? "If the text fits, your pager returns right away. Otherwise press Space to turn a page and q to leave."
                                                : "按你的分页设置，一屏放得下的文件会自动显示完，否则用空格翻页、小写 q 返回。";
        else result = ui_english ? "Press Space for the next screen or Up to move back a line. Press q when you are ready to leave."
                                 : "按空格看下一屏，按 ↑ 往回读一行。读完按 q 退出阅读。";
        break;
    case T_HEAD:
        why = ui_english ? "Read just the beginning. With head, the number after -n sets the line count."
                         : "只取开头几行。head 的 -n 后面写想读的行数。";
        snprintf(cmd, sizeof cmd, "head -n 2 %sindex.txt", prefix);
        result = ui_english ? "Look for 08:40 and 12:15. The third reminder is still in the file."
                            : "屏幕上会有 08:40 和 12:15 两条。第三条仍保留在文件里。"; break;
    case T_TAIL:
        why = ui_english ? "Now read from the other end. Ask tail for the last line of the same file."
                         : "换到另一端看。让 tail 取出同一份备忘的最后一行。";
        snprintf(cmd, sizeof cmd, "tail -n 1 %sindex.txt", prefix);
        result = ui_english ? "You should see the 18:30 reminder about picking up a battery."
                            : "这次只会读到 18:30 买一节电池。"; break;
    case T_CP:
        hint_unused_name(name, sizeof name, "draft");
        why = ui_english ? "Make an editable copy. After cp, give the original path and then a new name of your choice."
                         : "先做一份能编辑的草稿。cp 后先写原文件，再写副本，可以为副本另取一个新名字。";
        snprintf(cmd, sizeof cmd, "cp %sindex.txt %s%s", prefix, prefix, name);
        result = ui_english ? "The original stays in place. A successful copy usually prints nothing."
                            : "原件留在原处。复制成功时通常没有输出。"; break;
    case T_CMP:
        why = ui_english ? "Compare the original and your copy. cmp examines the two files byte by byte."
                         : "确认副本的内容。cmp 会逐个字节比较命令后面的两个文件。";
        snprintf(cmd, sizeof cmd, "cmp %sindex.txt %s", prefix, draft);
        result = ui_english ? "Silence means the contents match. If they differ, cmp reports where the difference begins."
                            : "如果内容相同，cmp 会安静地结束。如果不同，它会指出差异开始的位置。"; break;
    case T_NANO:
        if (edited_draft >= 0 && edited_draft == sh_draft) {
            why = ui_english ? "Your draft is saved. Open it for reading to check what the first line now says."
                             : "草稿已经保存。回到命令行，再读出第一行，看看刚才输入的字在不在。";
            snprintf(cmd,sizeof cmd,"head -n 1 %s",draft);
            result = ui_english ? "Look for your own words. If you wrote farther down, cat followed by the same filename shows all the lines."
                                : "找找你亲手写的那句话。如果你写在后面几行，可以用 cat 加同一个文件名读出全文。";
            break;
        }
        why = ui_english ? "Open your draft in nano. The cursor starts before the first letter. Type a short note, then press Return to leave the old text on the next line."
                         : "用 nano 打开草稿。光标在第一个字前面。直接写一句自己的便签，再按回车，原来的第一行就移到下面了。";
        snprintf(cmd, sizeof cmd, "nano %s", draft);
        result = ui_english ? "Hold Ctrl and press O (the letter) to save. Press Return to keep the filename.\nThen press Ctrl+X to close the editor and return to the shell."
                            : "按住 Ctrl 再按字母 O 保存。按回车确认文件名。\n接着按 Ctrl+X 退出编辑器，回到命令行。"; break;
    case T_WRITE:
        hint_unused_name(name, sizeof name, "memo");
        why = ui_english ? "Save a line to a new file. echo supplies the text. A single > replaces the destination’s contents."
                         : "把一行文字存进新文件。echo 提供文字，一个 > 会覆盖目标文件已有的内容。";
        snprintf(cmd, sizeof cmd, "echo 'first note' > %s%s", prefix, name);
        result = ui_english ? "The text went into the file. To read it, run cat with the same path you put after >."
                            : "这行文字已经写进文件。想读回来，另起一条命令，在 cat 后写上 > 右边的路径。"; break;
    case T_APPEND:
        why = ui_english ? "Add a reminder to your draft. Keep the quotes and replace coffee break with words of your own."
                         : "给你的草稿添一条备忘。可以保留单引号，把 coffee break 换成自己想记的文字。";
        snprintf(cmd, sizeof cmd, "echo 'coffee break' >> %s", draft);
        result = ui_english ? "The two adjacent > signs add the line at the end and keep all the earlier text."
                            : "这里的两个 > 紧挨着写。新文字会加在文件末尾，前面几行仍在。"; break;
    case T_GREP: {
        const char *s = sh_mark + strspn(sh_mark, " \t");
        if (*s) {
            char word[49], quoted[sizeof word * 4 + 3];
            size_t n = strcspn(s, " \t");
            if (n >= sizeof word) {
                n = sizeof word - 1;
                while (n && ((unsigned char)s[n] & 0xc0) == 0x80) --n;
            }
            memcpy(word, s, n);
            word[n] = 0;
            sh_quote(quoted, word);
            why = ui_english ? "Find your new reminder by a piece of its text. With -F, grep takes the search text literally."
                             : "用备忘中的一小段文字找回整行。grep 的 -F 表示照原文查找。";
            snprintf(cmd, sizeof cmd, "grep -F -- %s %s", quoted, draft);
            result = ui_english ? "Look for the complete reminder. Letter case matters. -- marks the end of the options."
                                : "看看输出里有没有那条完整的备忘。大小写要一致，-- 表示后面开始写查找内容。";
        } else {
            why = ui_english ? "Your added line contains only whitespace. grep can find lines that look empty."
                             : "你追加的一行只有空白。也可以用 grep 找出这种看起来空白的行。";
            snprintf(cmd, sizeof cmd, "grep '^[[:blank:]]*$' %s", draft);
            result = ui_english ? "Each matching line appears as a blank line." : "每找到一条，输出里就会多一行空白。";
        }
        break;
    }
    case T_PIPE:
        why = ui_english ? "Connect two commands with a vertical bar. Enter the entire line, including |, before pressing Return."
                         : "用竖线连接两条命令。把整行一起输入，包括中间的 |，最后再按回车。";
        snprintf(cmd, sizeof cmd, "cat %sindex.txt | head -n 1", prefix);
        result = ui_english ? "cat feeds all three reminders into head. Only the first line reaches the screen."
                            : "cat 把三条备忘送给 head，最后显示在屏幕上的只有第一条。"; break;
    case T_CUT:
        why = ui_english ? "Extract the hour from each reminder. -d sets the separator to a colon. -f 1 selects the first field."
                         : "取出每条备忘的小时数。-d 指定冒号为分隔符，-f 1 选择第一栏。";
        snprintf(cmd, sizeof cmd, "cut -d : -f 1 %sindex.txt", prefix);
        result = ui_english ? "You should see 08, 12 and 18, each on its own line."
                            : "会得到 08、12、18 三个值，各占一行。"; break;
    case T_WC:
        why = ui_english ? "Count the reminders. wc -l counts newline characters, one per reminder in this file."
                         : "数一数备忘。wc -l 统计换行符，这个文件每条备忘结尾都有一个换行符。";
        snprintf(cmd, sizeof cmd, "wc -l %sindex.txt", prefix);
        result = ui_english ? "The count should be 3. Here the lowercase L stands for lines."
                            : "读数应为 3。选项里的小写字母 l 代表行（lines）。"; break;
    case T_SORT:
        why = ui_english ? "Sort the labels so identical words appear next to one another."
                         : "给标签排序，让一样的词紧挨着显示。";
        snprintf(cmd, sizeof cmd, "sort %stags.txt", prefix);
        result = ui_english ? "Look for the groups home, read and work. The original file keeps its order."
                            : "找找排在一起的 home、read 和 work。原文件的顺序还在。"; break;
    case T_UNIQ:
        why = ui_english ? "Count each label. Send the sorted lines through a pipe to uniq -c, which counts adjacent repeats."
                         : "数数各个标签出现了几次。把排序结果用管道交给 uniq -c，让它统计相邻的相同行。";
        snprintf(cmd, sizeof cmd, "sort %stags.txt | uniq -c", prefix);
        result = ui_english ? "Check the numbers beside the words. There are two home labels and three read labels."
                            : "看每个词旁边的数字。home 有两条，read 有三条。"; break;
    case T_SYSTEM:
        why = ui_english ? "Check the system running this shell. uname can print two details on one line."
                         : "看一眼运行命令的这台机器。uname 可以把两项系统信息显示在同一行。";
        strcpy(cmd, "uname -sm");
        result = ui_english ? "Read left to right. -s gives the kernel name and -m gives the machine architecture."
                            : "从左往右读。-s 给出内核名称，-m 给出机器架构。"; break;
    case T_MACHINE:
        why = ui_english ? "Memory is managed in blocks called pages. Ask getconf how large one page is."
                         : "系统以“页”为单位管理内存。用 getconf 查看本机的一页有多大。";
        strcpy(cmd, "getconf PAGESIZE");
        result = ui_english ? "The number is in bytes. Different machines can report different page sizes."
                            : "读数的单位是字节。不同机器的页大小可能不同。"; break;
    case T_HISTORY:
        why = ui_english ? "Read the commands you have typed. Pipe the history into tail to see the last five entries."
                         : "找回敲过的命令。把 history 的输出送给 tail，读最近五条记录。";
        strcpy(cmd, "history | tail -n 5");
        result = ui_english ? "At the prompt, press Up to recall an earlier command. You can edit it before pressing Return."
                            : "回到输入处时，按 ↑ 可以调出旧命令。可以先修改，再按回车执行。"; break;
    case T_LOG:
        if (log_observation == 0) {
            why = ui_english ? "Read the last four lines of the session log. It keeps both commands and their output."
                             : "先读会话日志末尾的四行。这里会同时记下命令和输出。";
            snprintf(cmd, sizeof cmd, "tail -n 4 %ssession.log", prefix);
            result = ui_english ? "Look for something you typed earlier. The log grows as you use the shell."
                                : "找一找你刚才输入过的文字。随着操作继续，日志还会增长。";
        } else if (log_observation == 1) {
            why = ui_english ? "Add something you will recognize. You can replace window note with a phrase of your own."
                             : "留下一句等会儿能认出来的话。可以把「窗边的便签」换成你自己的文字。";
            strcpy(cmd, ui_english ? "echo 'window note'" : "echo '窗边的便签'");
            result = ui_english ? "Press Return and read your phrase back on the next line."
                                : "按回车，看看下一行印出来的那句话。";
        } else {
            why = ui_english ? "Find your phrase again in the log. This time ask for the last five lines."
                             : "再去同一份日志找回那句话。这次取末尾五行。";
            snprintf(cmd, sizeof cmd, "tail -n 5 %ssession.log", prefix);
            result = ui_english ? "Find the echo command, then its output. Those are two separate entries."
                                : "先找到 echo 命令，再找到它印出的文字。它们是两条独立记录。";
        }
        break;
    case T_FOLLOW:
        why = ui_english ? "Watch the session log as new entries arrive. Add -f to follow the end of the file."
                         : "在新增记录写入时阅读它们。给 tail 加上 -f，就可以持续关注文件末尾。";
        snprintf(cmd, sizeof cmd, "tail -n 3 -f %ssession.log", prefix);
        result = ui_english ? "Read the last three lines, then watch where new lines appear."
                            : "先读末尾三行，再看看新的一行出现在哪里。"; break;
    default:
        why = ui_english ? "Look up another command in the handbook." : "可以打开手册查一条想了解的命令。";
        strcpy(cmd, "man");
        result = ui_english ? "Choose a topic from the contents. Press q to return to the shell."
                            : "从目录中选择主题。按 q 回到命令行。"; break;
    }
    snprintf(guide, sizeof guide, "%s\n  %s\n%s", why, cmd, result);
    return guide;
}

struct sh_output { char text[SH_OUT_CAP]; size_t len; };
static void show_hint(void)
{
    const char *line = hint();
    while (*line) {
        size_t n = strcspn(line, "\n");
        if (n >= 2 && line[0] == ' ' && line[1] == ' ') {
            example_command("%.*s", (int)(n - 2), line + 2);
        } else note("%.*s",(int)n,line);
        line += n + (line[n] != 0);
    }
}

static void confirmed_step(int topic_id, int retried)
{
    char message[640] = "";
    switch (topic_id) {
    case T_PWD:
        snprintf(message,sizeof message,ui_english ? "Yes. %s is the folder you are working in."
                        : "你找到了，%s 就是你现在所在的文件夹。", shell_cwd());
        break;
    case T_LS:
        snprintf(message,sizeof message,ui_english ? "Your listing gives you the names you can use to open these files and folders."
                        : "你已经列出了目录里的项目，接下来可以照着清单里的名字打开它们。");
        break;
    case T_CD:
        snprintf(message,sizeof message,ui_english ? "You’re in %s now, so a short name like index.txt reaches the reminders."
                        : "你已经到了 %s，现在只写 index.txt 就能找到那份备忘。", shell_cwd());
        break;
    case T_UP:
        snprintf(message,sizeof message,ui_english ? "The two dots in your path took you up one level to %s."
                        : "你用路径里的两个点向上走了一层，到了 %s。", shell_cwd());
        break;
    case T_ABS:
        snprintf(message,sizeof message,ui_english ? "Your path began at /, so it reaches %s from any starting folder."
                        : "你从根目录 / 写出了完整路径，无论从哪里出发都能这样到达 %s。", shell_cwd());
        break;
    case T_DETAIL:
        snprintf(message,sizeof message,ui_english ? "Your detailed listing puts the size and permissions beside each name."
                        : "你调出了详细清单，现在可以顺着文件名所在的那一行读出大小和权限。");
        break;
    case T_MAN:
        snprintf(message,sizeof message,ui_english ? "You found the built-in handbook, where you can look up an unfamiliar command."
                        : "你已经找到了内置手册，以后遇到陌生命令可以用 man 查用法。");
        break;
    case T_CAT:
        snprintf(message,sizeof message,ui_english ? "With cat you read the reminders straight from index.txt."
                        : "你用 cat 直接读出了 index.txt 里的备忘。");
        break;
    case T_LESS:
        snprintf(message,sizeof message,ui_english ? "You opened a file in less, where you can set your own reading pace."
                        : "你用 less 打开了文件，可以自己决定什么时候翻到下一屏。");
        break;
    case T_HEAD:
        snprintf(message,sizeof message,ui_english ? "head returned just the first two lines of the reminders."
                        : "你用 head 取出了开头两行。第三条备忘还留在文件里。");
        break;
    case T_TAIL:
        snprintf(message,sizeof message,ui_english ? "You read from the end with tail, where a newly appended entry would appear."
                        : "你用 tail 从末尾取行，以后想找刚追加的记录就可以从这一端读。");
        break;
    case T_CP:
        snprintf(message,sizeof message,ui_english ? "You made an editable copy named %s while keeping the original reminders."
                        : "你得到了可编辑的副本 %s，原来的备忘也保留下来了。", sh_files[sh_draft].name);
        break;
    case T_CMP:
        if (!strcmp(sh_files[SH_INDEX].data, sh_files[sh_draft].data))
            snprintf(message,sizeof message,ui_english ? "Your comparison confirmed that the draft and the original contain exactly the same bytes."
                            : "你用 cmp 确认了草稿与原件的每一个字节都相同。");
        else
            snprintf(message,sizeof message,ui_english ? "Your comparison caught a difference between the draft and the original."
                            : "你用 cmp 查出了草稿与原件的内容已经不同。");
        break;
    case T_NANO:
        snprintf(message,sizeof message,ui_english ? "You saved your edits and opened %s again to read them back."
                        : "你保存了修改，又从命令行打开了 %s 查看改过的草稿。", sh_files[sh_draft].name);
        break;
    case T_WRITE:
        snprintf(message,sizeof message,ui_english ? "You directed the output into a file that you can open again later."
                        : "你用 > 把命令的输出写进了文件，过一会儿还能打开它再读。");
        break;
    case T_APPEND:
        snprintf(message,sizeof message,ui_english ? "Your new line is at the end of %s, with the earlier text still in place."
                        : "你写的那一行已经添在 %s 末尾，之前的文字都保留着。", sh_files[sh_draft].name);
        break;
    case T_GREP:
        if (strlen(sh_mark)<=96 && sh_mark[strspn(sh_mark," \t")] && ed_cells(sh_mark,strlen(sh_mark))<=20)
            snprintf(message,sizeof message,ui_english ? "There it is: your draft contains “%s”."
                     : "找到了。草稿里确实有你写下的「%s」。",sh_mark);
        else
            snprintf(message,sizeof message,ui_english ? "Your search picked out the line you added to the draft."
                     : "你用 grep 从草稿中找回了自己追加的那一行。");
        break;
    case T_PIPE:
        snprintf(message,sizeof message,ui_english ? "Your pipe passed one command’s output straight to the next command as input."
                        : "你接通了管道，前一条命令的输出直接成了下一条命令的输入。");
        break;
    case T_CUT:
        snprintf(message,sizeof message,ui_english ? "Those are the hours. cut kept the field to the left of each colon."
                        : "这些就是小时数。cut 把每个冒号左边的一栏取出来了。");
        break;
    case T_WC:
        snprintf(message,sizeof message,ui_english ? "You counted the input with wc, which can measure lines, words or bytes."
                        : "你用 wc 统计了输入，它可以按行、按词或按字节计数。");
        break;
    case T_SORT:
        snprintf(message,sizeof message,ui_english ? "You put the lines in order, which brings identical entries together."
                        : "你把各行排好了序，这样内容相同的条目就会挨在一起。");
        break;
    case T_UNIQ:
        snprintf(message,sizeof message,ui_english ? "You used uniq to keep one entry from each run of matching lines."
                        : "你用了 uniq，每组连续相同的行在输出里只占一条。");
        break;
    case T_SYSTEM:
        snprintf(message,sizeof message,ui_english ? "Your uname query tells you about the system running these commands."
                        : "你用 uname 查到了运行这些命令的系统信息。");
        break;
    case T_MACHINE:
        snprintf(message,sizeof message,ui_english ? "You queried the machine directly for its configuration."
                        : "你向本机查询了配置，读到的是这台机器实际报告的信息。");
        break;
    case T_HISTORY:
        snprintf(message,sizeof message,ui_english ? "You called up the command history, where you can find an earlier line to use again."
                        : "你调出了命令历史，以前敲过的命令可以从这里找回来再用。");
        break;
    case T_LOG:
        snprintf(message,sizeof message,ui_english ? "You read the session log, which keeps both the commands and the text they left behind."
                        : "你读到了会话日志，敲过的命令和它们留下的文字都在这里。");
        break;
    }
    if (*message) note("%s%s",retried ? (ui_english ? "That's it. " : "这次对了。") : "",message);
}

static int terminal_builtin(int argc, char **av, struct sh_output *out);
static int sh_add(struct sh_output *o, const char *s)
{
    size_t n = strlen(s);
    if (n >= sizeof o->text - o->len) { problem(ui_english ? "output exceeds the practice shell buffer" : "输出超过本次练习缓冲区。"); return 0; }
    memcpy(o->text + o->len, s, n + 1);
    o->len += n;
    return 1;
}

/* Only the installed host's read-only system queries cross the practice
   volume boundary. Their byte stream can be piped back into exercise files. */
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/utsname.h>

#if defined(__APPLE__)
#include <dlfcn.h>
#if defined(NEWBIE_MACOS_AUDIO_ABI) && NEWBIE_MACOS_AUDIO_ABI
/* SDK-less macOS cross-builds use the public ABI from AudioHardwareBase.h,
   AudioHardware.h and AudioServices.h for the two dlsym calls below. */
typedef uint32_t UInt32;
typedef int32_t OSStatus;
typedef float Float32;
typedef UInt32 AudioObjectID;
typedef AudioObjectID AudioDeviceID;
typedef UInt32 SystemSoundID;
typedef struct AudioObjectPropertyAddress {
    UInt32 mSelector;
    UInt32 mScope;
    UInt32 mElement;
} AudioObjectPropertyAddress;
enum {
    kAudioObjectSystemObject = 1,
    kAudioHardwarePropertyDefaultSystemOutputDevice = 0x734f7574, /* sOut */
    kAudioObjectPropertyScopeGlobal = 0x676c6f62, /* glob */
    kAudioDevicePropertyScopeOutput = 0x6f757470, /* outp */
    kAudioDevicePropertyMute = 0x6d757465, /* mute */
    kAudioDevicePropertyVolumeScalar = 0x766f6c6d, /* volm */
    kSystemSoundID_UserPreferredAlert = 0x1000
};
#else
#include <CoreAudio/AudioHardware.h>
#include <AudioToolbox/AudioServices.h>
#endif
#elif defined(__linux__)
#include <dlfcn.h>
/* Old glibc releases provide these in a separate libdl. Building with
   -ldl enables the desktop sound theme on those installations too. */
#if defined(__GNUC__)
#pragma weak dlopen
#pragma weak dlsym
#endif
#endif
#if defined(__has_include)
# if __has_include(<sys/soundcard.h>) && !defined(__APPLE__)
#  include <sys/soundcard.h>
# elif __has_include(<linux/soundcard.h>) && defined(__linux__)
#  include <linux/soundcard.h>
# endif
#endif

static int sound_native;
static const char *sound_route;

static int sound_remote(void)
{
    return getenv("SSH_CONNECTION") || getenv("SSH_CLIENT") || getenv("SSH_TTY");
}

#if defined(__APPLE__)
static OSStatus (*nb_audio_get)(AudioObjectID, const AudioObjectPropertyAddress *,
                              UInt32, const void *, UInt32 *, void *);
static void (*nb_audio_alert)(SystemSoundID);
static int mac_audio(void)
{
    static int loaded;
    if (!loaded) {
        loaded = 1;
        void *core = dlopen("/System/Library/Frameworks/CoreAudio.framework/CoreAudio", RTLD_LAZY | RTLD_LOCAL);
        void *toolbox = dlopen("/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox", RTLD_LAZY | RTLD_LOCAL);
        void *get = core ? dlsym(core, "AudioObjectGetPropertyData") : NULL;
        void *alert = toolbox ? dlsym(toolbox, "AudioServicesPlayAlertSound") : NULL;
        memcpy(&nb_audio_get, &get, sizeof nb_audio_get);
        memcpy(&nb_audio_alert, &alert, sizeof nb_audio_alert);
    }
    return nb_audio_alert != NULL;
}

static int mac_muted(void)
{
    mac_audio();
    if (!nb_audio_get) return 0;
    AudioObjectPropertyAddress p = { kAudioHardwarePropertyDefaultSystemOutputDevice,
                                     kAudioObjectPropertyScopeGlobal, 0 };
    AudioDeviceID id = 0;
    UInt32 size = sizeof id;
    if (nb_audio_get(kAudioObjectSystemObject, &p, 0, NULL, &size, &id) || !id) return 0;
    UInt32 mute = 0;
    p.mSelector = kAudioDevicePropertyMute;
    p.mScope = kAudioDevicePropertyScopeOutput;
    size = sizeof mute;
    if (!nb_audio_get(id, &p, 0, NULL, &size, &mute) && mute) return 1;
    Float32 gain = 1;
    p.mSelector = kAudioDevicePropertyVolumeScalar;
    size = sizeof gain;
    return !nb_audio_get(id, &p, 0, NULL, &size, &gain) && gain <= 0;
}
#endif

#if defined(__linux__)
/* libcanberra's context is opaque. Its back end follows the user's desktop
   sound theme and default output sink (PulseAudio/PipeWire on many systems). */
struct ca_context;
static struct ca_context *nb_theme;
static int (*nb_theme_play)(struct ca_context *, uint32_t, ...);
static int (*nb_theme_destroy)(struct ca_context *);

static void theme_cleanup(void)
{
    if (nb_theme && nb_theme_destroy) nb_theme_destroy(nb_theme);
}
static int desktop_audio(void)
{
    static int attempted;
    if (!attempted) {
        attempted = 1;
        if (!dlopen || !dlsym) return 0;
        void *lib = dlopen("libcanberra.so.0", RTLD_LAZY | RTLD_LOCAL);
        if (!lib) return 0;
        int (*create)(struct ca_context **);
        int (*open_context)(struct ca_context *);
        void *sym = dlsym(lib, "ca_context_create");
        memcpy(&create, &sym, sizeof create);
        sym = dlsym(lib, "ca_context_open");
        memcpy(&open_context, &sym, sizeof open_context);
        sym = dlsym(lib, "ca_context_play");
        memcpy(&nb_theme_play, &sym, sizeof nb_theme_play);
        sym = dlsym(lib, "ca_context_destroy");
        memcpy(&nb_theme_destroy, &sym, sizeof nb_theme_destroy);
        if (create && open_context && nb_theme_play && nb_theme_destroy && create(&nb_theme) >= 0) {
            if (open_context(nb_theme) >= 0) atexit(theme_cleanup);
            else { nb_theme_destroy(nb_theme); nb_theme = NULL; }
        }
    }
    return nb_theme != NULL;
}
#endif

#if defined(SNDCTL_DSP_SETFMT) && defined(AFMT_U8)
static int oss_available(void)
{
    struct stat s;
    return stat("/dev/dsp", &s) == 0 && S_ISCHR(s.st_mode) && access("/dev/dsp", W_OK) == 0;
}
static int oss_muted(void)
{
#ifdef SOUND_MIXER_READ_VOLUME
    int fd = open("/dev/mixer", O_RDONLY | O_NONBLOCK);
    if (fd >= 0) {
        int value = 0;
        int silent = ioctl(fd, SOUND_MIXER_READ_VOLUME, &value) == 0 && (value & 0xffff) == 0;
        close(fd);
        return silent;
    }
#endif
    return 0;
}
static void oss_tick(void)
{
    int fd = open("/dev/dsp", O_WRONLY | O_NONBLOCK);
    if (fd < 0) return;
    int fmt = AFMT_U8, channels = 1, rate = 8000;
    if (ioctl(fd, SNDCTL_DSP_SETFMT, &fmt) == 0 && fmt == AFMT_U8 &&
        ioctl(fd, SNDCTL_DSP_CHANNELS, &channels) == 0 && channels == 1 &&
        ioctl(fd, SNDCTL_DSP_SPEED, &rate) == 0 && rate >= 6000 && rate <= 12000) {
        /* Two faint damped contact clicks, approximately 46 ms including the gap. */
        unsigned char samples[552];
        int n = rate * 46 / 1000;
        for (int i = 0; i < n; ++i) {
            int ms = i * 1000 / rate, phase = ms >= 33 ? ms - 33 : ms;
            int envelope = phase < 8 ? 8 - phase : 0;
            samples[i] = (unsigned char)(128 + ((i * 1700 / rate) & 1 ? envelope : -envelope));
        }
        (void)write(fd, samples, (size_t)n);
    }
    close(fd);
}
#endif

static const char *native_route(void)
{
    if (sound_remote()) return NULL;
#if defined(__APPLE__)
    if (mac_audio()) return "AudioToolbox";
#elif defined(__linux__)
    if (desktop_audio()) return "libcanberra";
#endif
#if defined(SNDCTL_DSP_SETFMT) && defined(AFMT_U8)
    if (oss_available()) return "OSS";
#endif
    return NULL;
}

static int local_mute(void)
{
    if (sound_remote()) return 0;
#ifdef __APPLE__
    return mac_muted();
#elif defined(SNDCTL_DSP_SETFMT) && defined(AFMT_U8)
    if (sound_native && sound_route && !strcmp(sound_route, "OSS")) return oss_muted();
#endif
    return 0;
}

static void sound_event(void)
{
    static int64_t next;
    if (!audible) return;
    int64_t now = monotonic_ms();
    if (now < next) return;
    next = now + 9000;
    if (local_mute()) return;
    if (!sound_native || sound_remote()) { putchar('\a'); fflush(stdout); return; }
#ifdef __APPLE__
    if (nb_audio_alert) nb_audio_alert(kSystemSoundID_UserPreferredAlert);
#elif defined(__linux__)
    if (sound_route && !strcmp(sound_route, "libcanberra")) {
        nb_theme_play(nb_theme, 0, "event.id", "bell-terminal", "media.role", "event",
                      "application.name", "newbie-shell", (const char *)NULL);
        return;
    }
#endif
#if defined(SNDCTL_DSP_SETFMT) && defined(AFMT_U8)
    if (sound_route && !strcmp(sound_route, "OSS")) oss_tick();
#endif
}

static void retransmit(const char *text, int row, int column, int beats)
{
    if (!alt_screen) return;
    if (retry_line.count) {
        if (beats > retry_line.count) retry_line.count = beats;
        return;
    }
    int64_t now = monotonic_ms();
    if (now < retry_line.ready) return;
    const char *tail = end_fragment(text, 4);
    size_t n = strlen(tail);
    if (n >= sizeof retry_line.text) {
        n = sizeof retry_line.text - 1;
        while (n && ((unsigned char)tail[n] & 0xc0) == 0x80) --n;
    }
    memcpy(retry_line.text, tail, n);
    retry_line.text[n] = 0;
    retry_line.row = row;
    retry_line.column = column;
    retry_line.jitter = n ? (unsigned char)tail[n-1] & 7u : 0;
    retry_line.beat = 0;
    retry_line.count = beats;
    retry_line.due = now;
}

static int retry_tick(int wait)
{
    static const unsigned gaps[] = {32, 116, 28, 37, 177, 25, 36};
    if (!retry_line.count) return wait;
    int64_t now = monotonic_ms();
    if (now >= retry_line.due) {
        int beat = retry_line.beat++;
        struct winsize w = dimensions();
        if (w.ws_col >= 12 && w.ws_row >= 3 && retry_line.text[0]) {
            int y = retry_line.row, x = retry_line.column + (beat % 3);
            if (y >= w.ws_row) y = w.ws_row - 1;
            if (x > w.ws_col - 6) x = w.ws_col - 6;
            if (x < 1) x = 1;
            printf("\0337\033[%d;%dH", y < 1 ? 1 : y, x);
            fputs(color ? (beat%2 ? "\033[38;5;73m" : "\033[38;5;131m") : "\033[2m", stdout);
            fputs(retry_line.text, stdout);
            if (beat) overprint(retry_line.text,strlen(retry_line.text),(unsigned)beat);
            fputs("\033[0m\0338", stdout);
        }
        if (audible) {
            if (sound_native) {
                if (!beat) sound_event();
            } else if (!local_mute()) putchar('\a');
        }
        fflush(stdout);
        if (retry_line.beat == retry_line.count) {
            retry_line.count = 0;
            retry_line.ready = now + 1250;
            return wait;
        }
        retry_line.due = now + gaps[beat] + retry_line.jitter;
    }
    int left = (int)(retry_line.due - now);
    return left < wait ? left : wait;
}

static int sound_command(int argc, char **av, struct sh_output *out)
{
    if (argc > 2) { problem("sound [status | on | native | bell | off]"); return 0; }
    const char *action = argc == 2 ? av[1] : "status";
    if (!strcmp(action, "off")) { audible = 0; sound_native = 0; }
    else if (!strcmp(action, "bell")) { audible = 1; sound_native = 0; }
    else if (!strcmp(action, "on") || !strcmp(action, "native")) {
        const char *route = native_route();
        if (!route && !sound_remote() && !strcmp(action, "native")) {
            problem("%s", ui_english ? "sound: native output is unavailable; try sound bell." : "sound: 本机没有可用的原生后端；sound bell 可使用终端铃声。");
            return 0;
        }
        sound_route = route;
        sound_native = route != NULL;
        audible = 1;
    } else if (strcmp(action, "status")) {
        problem("sound [status | on | native | bell | off]"); return 0;
    }
    char status[180];
    snprintf(status, sizeof status, "sound: %s%s%s\n",
             !audible ? "off" : sound_native ? sound_route : "terminal BEL",
             audible && sound_remote() ? " (SSH client)" : "",
             audible && local_mute() ? " (muted)" : "");
    return sh_add(out, status);
}

/* Read-only native tools are invoked by absolute path with a closed set of
   options. In particular no expression or shell text reaches an interpreter. */
static int host_request(int argc, char **av)
{
    const char *cmd = av[0];
    if (!strcmp(cmd, "uname")) {
        for (int i = 1; i < argc; ++i)
            if (av[i][0] != '-' || !av[i][1] ||
                strspn(av[i]+1, "asnrmv") != strlen(av[i]+1)) return 0;
        return 1;
    }
    if (!strcmp(cmd, "getconf"))
        return argc == 2 && (!strcmp(av[1], "PAGESIZE") || !strcmp(av[1], "PAGE_SIZE") ||
                            !strcmp(av[1], "ARG_MAX") || !strcmp(av[1], "LONG_BIT") ||
                            !strcmp(av[1], "OPEN_MAX"));
#if defined(__linux__)
    if (!strcmp(cmd, "lscpu")) return argc == 1;
#else
    if (!strcmp(cmd, "sysctl")) {
        int n = argc >= 2 && !strcmp(av[1], "-n") ? 2 : 1;
        if (argc == n) return 0;
        for (; n < argc; ++n)
            if (strcmp(av[n], "hw.ncpu") && strcmp(av[n], "hw.machine") && strcmp(av[n], "hw.model") &&
                strcmp(av[n], "hw.pagesize") && strcmp(av[n], "kern.ostype") && strcmp(av[n], "kern.osrelease")) return 0;
        return 1;
    }
#endif
    return 0;
}

static int host_tool(const char *cmd)
{
    return !strcmp(cmd, "uname") || !strcmp(cmd, "getconf") ||
#ifdef __linux__
           !strcmp(cmd, "lscpu");
#else
           !strcmp(cmd, "sysctl");
#endif
}

/* Small base images sometimes ship libc without the getconf front end.
   These two portable lessons can still ask the kernel/libc directly. */
static int base_query(int argc, char **av, struct sh_output *out)
{
    char line[64];
    if (!strcmp(av[0], "getconf")) {
        long value;
        errno = 0;
        if (!strcmp(av[1], "LONG_BIT")) value = (long)(sizeof(long) * CHAR_BIT);
        else if (!strcmp(av[1], "ARG_MAX")) value = sysconf(_SC_ARG_MAX);
        else if (!strcmp(av[1], "OPEN_MAX")) value = sysconf(_SC_OPEN_MAX);
        else value = sysconf(_SC_PAGESIZE);
        if (value == -1 && errno) { problem("getconf: %s", strerror(errno)); return 0; }
        if (value == -1) return sh_add(out, "undefined\n");
        snprintf(line, sizeof line, "%ld\n", value);
        return sh_add(out, line);
    }
    if (!strcmp(av[0], "uname")) {
        struct utsname u;
        if (uname(&u) != 0) { problem("uname: %s", strerror(errno)); return 0; }
        const char *fields[] = {u.sysname,u.nodename,u.release,u.version,u.machine};
        const char *letters = "snrvm";
        for (int j = 0; letters[j]; ++j) {
            int wanted = argc == 1 && j == 0;
            for (int i = 1; i < argc; ++i)
                if (strchr(av[i], 'a') || strchr(av[i], letters[j])) wanted = 1;
            if (wanted && ((out->len && !sh_add(out, " ")) || !sh_add(out, fields[j]))) return 0;
        }
        return sh_add(out, "\n");
    }
    problem(ui_english ? "%s: utility unavailable on this system." : "%s: 本系统未安装这个工具。",av[0]);
    return 0;
}

static int host_query(int argc, char **av, struct sh_output *out)
{
    if (!host_request(argc, av)) {
        problem(ui_english ? "%s: see help %s for the supported read-only queries." : "%s: 用 help %s 查看可查询的只读项目。",av[0],av[0]);
        return 0;
    }
    const char *const paths[] = { "/usr/bin/", "/bin/", "/sbin/", "/usr/sbin/" };
    char path[80];
    int found = 0;
    for (size_t i = 0; i < sizeof paths / sizeof *paths; ++i) {
        snprintf(path,sizeof path,"%s%s",paths[i],av[0]);
        if (access(path, X_OK) == 0) { found = 1; break; }
    }
    if (!found) return base_query(argc, av, out);
    int stream[2];
    if (pipe(stream) != 0) { problem("pipe: %s",strerror(errno)); return 0; }
    char *args[49];
    for (int i = 0; i < argc; ++i) args[i] = av[i];
    args[argc] = NULL;
    pid_t pid = fork();
    if (!pid) {
        close(stream[0]);
        if (dup2(stream[1],STDOUT_FILENO) < 0 || dup2(stream[1],STDERR_FILENO) < 0) _exit(126);
        close(stream[1]);
        execv(path,args);
        _exit(127);
    }
    close(stream[1]);
    if (pid < 0) { close(stream[0]); problem("fork: %s",strerror(errno)); return 0; }
    char raw[SH_OUT_CAP];
    size_t used = 0;
    int overflow = 0, failed = 0;
    for (;;) {
        char buf[1024];
        ssize_t n = read(stream[0],buf,sizeof buf);
        if (!n) break;
        if (n < 0) { if (errno == EINTR && !stopping) continue; failed = 1; break; }
        if ((size_t)n > sizeof raw - 1 - used) { overflow = 1; break; }
        memcpy(raw + used,buf,(size_t)n); used += (size_t)n;
    }
    close(stream[0]);
    if (overflow || failed || stopping) kill(pid,SIGTERM);
    int status;
    pid_t waited;
    do { waited = waitpid(pid,&status,0); } while (waited < 0 && errno == EINTR);
    if (overflow) { problem(ui_english ? "%s: output exceeds the %d-byte practice pipe." : "%s: 输出超过练习管道的 %d 字节容量。",av[0],SH_OUT_CAP-1); return 0; }
    if (failed || waited < 0) { problem(ui_english ? "%s: could not read utility output." : "%s: 无法读取进程输出。",av[0]); return 0; }
    /* Treat data fields as text, even when a host name or firmware string
       contains terminal controls. Preserve ordinary whitespace and UTF-8. */
    for (size_t i=0; i<used;) {
        if (raw[i]=='\n' || raw[i]=='\t') { ++i; continue; }
        int width, n=term_glyph(raw+i,used-i,&width);
        if (n<1) { raw[i++]='?'; continue; }
        i+=(size_t)n;
    }
    raw[used]=0;
    if (!WIFEXITED(status) || WEXITSTATUS(status)) {
        if (used && raw[used-1]=='\n') raw[--used]=0;
        problem("%s", used ? raw : "system query failed");
        return 0;
    }
    return sh_add(out,raw);
}


/* A repeated inquiry leaves its preceding answer in a different column.
   Only the display is changed; commands downstream still see the host data. */
static void host_afterimage(const char *answer)
{
    static char previous[64];
    if (previous[0] && experience() >= 2)
        margin_echo(previous, screen_cols() - 13, experience());
    size_t n = strcspn(answer, "\n");
    char line[256];
    if (n >= sizeof line) n = sizeof line - 1;
    memcpy(line, answer, n);
    line[n] = 0;
    snprintf(previous, sizeof previous, "%s", end_fragment(line, 6));
}

static int sh_store(struct sh_path p, const char *data, int append)
{
    if (p.id < -1) { problem(ui_english ? "cannot write: destination has no usable parent directory" : "无法写入：上层目录不存在。"); return -1; }
    if (p.id >= 0 && sh_files[p.id].directory) { problem(ui_english ? "%s: Is a directory" : "%s: 是目录", sh_files[p.id].path); return -1; }
    if (p.id >= 0 && p.id < SH_INITIAL) { problem(ui_english ? "%s: Read-only file" : "%s: 只读文件", sh_files[p.id].path); return -1; }
    size_t used = p.id >= 0 && append ? strlen(sh_files[p.id].data) : 0;
    if (strlen(data) >= SH_CAP - used) { problem(ui_english ? "practice file exceeds 4095 bytes" : "练习文件的容量是 4095 字节。"); return -1; }
    if (p.id < 0) {
        if (sh_count == SH_FILES) { problem(ui_english ? "practice directory is full" : "练习目录已满。"); return -1; }
        p.id = sh_count++;
        sh_seed(p.id, p.parent, 0, p.leaf, "");
    }
    memcpy(sh_files[p.id].data + used, data, strlen(data) + 1);
    sh_files[p.id].modified = time(NULL);
    return p.id;
}

static void path_hint(const char *name)
{
    if (!guide_enabled) return;
    struct sh_path p = sh_resolve(name);
    char quoted[4 * SH_PATH + 3];
    int item = p.id;
    if (item < 0 && p.parent >= 0) item = sh_child(p.parent, p.leaf);
    if (item >= 0 && !sh_files[item].directory) {
        /* Covers both "cd file" and a file used as a path component. */
        sh_quote(quoted, sh_files[item].path);
        note(ui_english ? "The name %s leads to a file. Only a directory can contain more names. To read this file, enter the line below."
                        : "找到了 %s，它是一份文件。只有目录才能继续向下找其他名字。想读这份文件，可以输入下面一行。", sh_files[item].name);
        example_command("cat %s", quoted);
        return;
    }
    if (!strchr(name, '/') && sh_here != SH_NOTES) {
        int elsewhere = sh_child(SH_NOTES, name);
        if (elsewhere >= 0) {
            sh_quote(quoted, sh_files[elsewhere].path);
            note(ui_english ? "That short name was looked up in %s. The file in the notes folder has the full path %s. To work in its folder, enter cd /workshop/notes. To use the full filename instead, press Up and edit the path."
                            : "这个短名字会从当前位置 %s 开始找。笔记目录里的同名文件全路径是 %s。要进入它所在的目录，可以输入 cd /workshop/notes。要直接使用完整文件名，按 ↑ 调回原命令修改路径。", shell_cwd(), quoted);
            return;
        }
    }
    if (p.parent >= 0 && item < 0) {
        sh_quote(quoted, sh_files[p.parent].path);
        note(ui_english ? "The directory %s was found. It has no entry named %s. List its names with the line below. After that, press Up twice to edit your original command."
                        : "已经找到了目录 %s，这一层没有名叫 %s 的项目。用下面一行列出实际名称，看过后按两次 ↑ 就能调回原命令修改。", sh_files[p.parent].path, p.leaf);
        example_command("ls %s", quoted);
    } else {
        note(ui_english ? "At the prompt, use pwd to check where you are and ls to list the names there. Press Up to recall earlier commands and edit the path."
                        : "回到提示符后，用 pwd 看自己在哪儿，用 ls 看这一层的名称。按 ↑ 可以逐条调回旧命令，修改路径再回车。");
    }
}

static int sh_readable(const char *cmd, const char *path)
{
    int id = sh_resolve(path).id;
    if (id < 0) {
        problem(ui_english ? "%s: %s: No such file or directory" : "%s: %s: 没有这个文件", cmd, path);
        path_hint(path);
    }
    else if (sh_files[id].directory) {
        problem(ui_english ? "%s: %s: Is a directory" : "%s: %s: 是目录", cmd, path);
        if (guide_enabled) {
            char quoted[4 * SH_PATH + 3];
            sh_quote(quoted, sh_files[id].path);
            note(ui_english ? "%s needs a file here. The path you supplied reaches a directory. List it with the line below, then press Up twice and add the filename you want to the path."
                            : "%s 在这里需要一个文件。你写的路径已经找到了一个目录。用下面一行查看里面的名称，再按两次 ↑ 调回原命令，用 / 把目录和要读的文件名连起来。", cmd);
            example_command("ls %s", quoted);
        }
    }
    else return id;
    return -1;
}

static int style_sort_key;

static int sh_by_name(const void *a, const void *b)
{
    int x=*(const int *)a, y=*(const int *)b;
    if (style_sort_key == 't' && sh_files[x].modified != sh_files[y].modified)
        return sh_files[x].modified > sh_files[y].modified ? -1 : 1;
    if (style_sort_key == 'S') {
        size_t sx=sh_files[x].directory ? 0 : strlen(sh_content(x));
        size_t sy=sh_files[y].directory ? 0 : strlen(sh_content(y));
        if (sx!=sy) return sx>sy ? -1 : 1;
    }
    return strcoll(sh_files[x].name, sh_files[y].name);
}

static void style_file_color(char *code, size_t cap, const char *name, int dir)
{
    code[0] = 0;
    const char *ls = style_env("LS_COLORS");
    if (style_bsd && (!*ls || *style_env("LSCOLORS"))) {
        if (!dir) return;
        const char *pair = style_env("LSCOLORS");
        if (!pair[0] || !pair[1]) pair = "ex";
        int fg = tolower((unsigned char)pair[0]), bg = tolower((unsigned char)pair[1]);
        size_t used = 0;
        if (isupper((unsigned char)pair[0])) code[used++] = '1';
        if (fg >= 'a' && fg <= 'h')
            used += (size_t)snprintf(code+used,cap-used,"%s%d",used ? ";" : "",30+fg-'a');
        if (bg >= 'a' && bg <= 'h')
            snprintf(code+used,cap-used,"%s%d",used ? ";" : "",40+bg-'a');
        else code[used]=0;
        return;
    }
    if (dir) snprintf(code,cap,"01;34");
    int extension = 0;
    while (*ls) {
        size_t n = strcspn(ls, ":");
        const char *eq = memchr(ls,'=',n);
        if (eq) {
            size_t k = (size_t)(eq-ls), value = n-k-1;
            int match = k == 2 && !memcmp(ls,dir ? "di":"fi",2) && !extension;
            if (!dir && k>1 && ls[0]=='*' && strlen(name)>=k-1 &&
                !memcmp(name+strlen(name)-(k-1),ls+1,k-1)) {
                match=1; extension=1;
            }
            if (match && value < cap && strspn(eq+1,"0123456789;") == value)
                snprintf(code,cap,"%.*s",(int)value,eq+1);
        }
        ls+=n; if (*ls) ++ls;
    }
}

struct style_entry {
    int id, name_width, links;
    const char *name;
    char size[32];
};

static int sh_list(int argc, char **av, struct sh_output *out, int *listed, int to_terminal, int *detailed)
{
    int all=0, almost=0, human=0, slash=0, columns=to_terminal, across=0;
    int detail=0, options=1, group=1, reverse=0, numeric=0;
    const char *path=NULL;
    style_sort_key=0;
    int colorful = to_terminal && (*style_env("LS_COLORS") || *style_env("CLICOLOR"));
    if (*style_env("CLICOLOR_FORCE") && strcmp(style_env("CLICOLOR_FORCE"),"0")) colorful=1;
    if (*style_env("NO_COLOR")) colorful=0;
    for (int i=1;i<argc;++i) {
        const char *arg=av[i];
        if (options && !strcmp(arg,"--")) { options=0; continue; }
        if (options && (!strcmp(arg,"--color") || !strncmp(arg,"--color=",8))) {
            const char *when = !strcmp(arg,"--color") ? "always" : arg+8;
            if (!strcmp(when,"always")) colorful=1;
            else if (!strcmp(when,"never")) colorful=0;
            else if (!strcmp(when,"auto")) colorful=to_terminal;
            else { problem("ls: --color=auto|always|never"); return 0; }
            continue;
        }
        if (options && arg[0]=='-' && arg[1]) {
            for (const char *p=arg+1;*p;++p) {
                switch (*p) {
                    case 'a': all=1; break;
                    case 'A': almost=1; break;
                    case 'r': reverse=1; break;
                    case 't': case 'S': style_sort_key=*p; break;
                    case 'n': numeric=1; detail=1; break;
                    case 'l': detail=1; break;
                    case 'h': human=1; break;
                    case '1': columns=0; detail=0; break;
                    case 'C': case 'x': columns=1; detail=0; across=(*p=='x'); break;
                    case 'p': case 'F': slash=1; break;
                    case 'G': if (style_bsd) colorful=to_terminal; else group=0; break;
                    default: problem(ui_english ? "ls: unsupported option -- %c" : "ls: 未支持选项 -%c；用 help ls 查看写法。", *p); return 0;
                }
            }
        } else if (path) { problem(ui_english ? "usage: ls [-alh1pF] [path]" : "用法：ls [-alh1pF] [路径]"); return 0; }
        else path=arg;
    }
    *detailed=detail && (all || almost);
    int id=path ? sh_resolve(path).id : sh_here;
    if (id<0) { problem(ui_english ? "ls: %s: No such file or directory" : "ls: %s: 没有这个文件或目录",path); path_hint(path); return 0; }
    int ids[SH_FILES+2], count=0;
    struct style_entry entries[SH_FILES+2];
    if (sh_files[id].directory) {
        *listed=id;
        if (all) { ids[count++]=id; ids[count++]=sh_files[id].parent; }
        int start=count;
        for (int i=1;i<sh_count;++i)
            if (sh_files[i].parent==id && (all || almost || sh_files[i].name[0]!='.')) ids[count++]=i;
        qsort(ids+start,(size_t)(count-start),sizeof *ids,sh_by_name);
    } else ids[count++]=id;
    int max_size=1, max_links=1;
    for (int i=0;i<count;++i) {
        int j = reverse ? count-1-i : i;
        struct style_entry *e=&entries[i];
        e->id=ids[j];
        const struct sh_file *f=&sh_files[e->id];
        e->name=all && sh_files[id].directory && j<2 ? (j ? "..":".") : (!sh_files[id].directory && path ? path : f->name);
        e->name_width=ed_cells(e->name,strlen(e->name))+(slash && f->directory);
        if (!detail) continue;
        size_t bytes = f->directory ? 0 : strlen(sh_content(e->id));
        if (human && bytes>=1024) snprintf(e->size,sizeof e->size,"%.1fK",(double)bytes/1024);
        else snprintf(e->size,sizeof e->size,"%zu%s",bytes,style_bsd && human ? "B":"");
        if ((int)strlen(e->size)>max_size) max_size=(int)strlen(e->size);
        e->links=f->directory ? 2 : 1;
        if (f->directory) {
            for (int k=1;k<sh_count;++k) if (sh_files[k].directory && sh_files[k].parent==e->id) ++e->links;
        }
        if (e->links>=10) max_links=2;
    }
    /* Disk blocks allocated by these in-memory files are zero. */
    if (detail && sh_files[id].directory && !sh_add(out,"total 0\n")) return 0;
    if (!count) return 1;
    int ncol=1, nrow=count, widths[SH_FILES+2]={0};
    if (columns && !detail) {
        int limit=screen_cols();
        for (int trial=count;trial>=1;--trial) {
            int rows=(count+trial-1)/trial, occupied=0;
            memset(widths,0,sizeof widths);
            for (int i=0;i<count;++i) {
                int col=across ? i%trial : i/rows;
                if (widths[col]<entries[i].name_width) widths[col]=entries[i].name_width;
            }
            for (int i=0;i<trial && widths[i];++i) occupied+=widths[i]+(i ? 2:0);
            if (occupied<=limit || trial==1) { ncol=trial; nrow=rows; break; }
        }
    }
    for (int r=0;r<nrow;++r) {
        for (int c=0;c<ncol;++c) {
            int i=across ? r*ncol+c : c*nrow+r;
            if (i>=count) break;
            const struct style_entry *e=&entries[i];
            const struct sh_file *f=&sh_files[e->id];
            if (detail) {
                char stamp[96]="-", info[544], uid[24], gid[24];
                snprintf(uid,sizeof uid,"%lu",(unsigned long)geteuid());
                snprintf(gid,sizeof gid,"%lu",(unsigned long)getegid());
                const char *fmt="%b %e %H:%M";
                const char *ts=style_env("TIME_STYLE");
                if (!style_bsd) {
                    if (!strcmp(ts,"long-iso")) fmt="%Y-%m-%d %H:%M";
                    else if (!strcmp(ts,"full-iso")) fmt="%Y-%m-%d %H:%M:%S.000000000 %z";
                    else if (!strcmp(ts,"iso")) fmt="%m-%d %H:%M";
                }
                const struct tm *tm=localtime(&f->modified);
                if (tm) strftime(stamp,sizeof stamp,fmt,tm);
                snprintf(info,sizeof info,"%s %*d %s%s%s  %*s %s ",f->directory ?
                         "drwxr-xr-x" : e->id<SH_INITIAL ? "-r--r--r--":"-rw-r--r--",
                         max_links,e->links,numeric ? uid:style_user,group ? " ":"",
                         group ? (numeric ? gid:style_group):"",max_size,e->size,stamp);
                if (!sh_add(out,info)) return 0;
            }
            char ink[64]="";
            if (colorful) style_file_color(ink,sizeof ink,e->name,f->directory);
            if (*ink && (!sh_add(out,"\033[") || !sh_add(out,ink) || !sh_add(out,"m"))) return 0;
            if (!sh_add(out,e->name)) return 0;
            if (*ink && !sh_add(out,"\033[0m")) return 0;
            if (slash && f->directory && !sh_add(out,"/")) return 0;
            if (c+1<ncol && (across ? i+1 : i+nrow)<count) {
                int pad=widths[c]-e->name_width+2;
                while (pad-- > 0) if (!sh_add(out," ")) return 0;
            }
        }
        if (!sh_add(out,"\n")) return 0;
    }
    return 1;
}

/* Source is the file whose text flows down this pipeline. A command with no
   file operand reads the previous stage, just as a filter reads stdin. */
static const char *sh_input_data(const char *cmd, const char *operand, const char *pipe_text, int *source)
{
    if (!operand) {
        if (pipe_text) return pipe_text;
        problem(ui_english ? "%s: give a filename or pipe input from another command" : "%s: 请指定文件，或用 | 从上一条命令读取。", cmd);
        return NULL;
    }
    *source = sh_readable(cmd, operand);
    return *source < 0 ? NULL : sh_content(*source);
}

static int sh_grep(int argc, char **av, const char *input, int *source, struct sh_output *o)
{
    const char *pat = NULL, *operand = NULL;
    int fixed = 0, options = 1;
    for (int i = 1; i < argc; ++i) {
        if (options && !strcmp(av[i], "--")) { options = 0; continue; }
        if (options && !strcmp(av[i], "-F")) { fixed = 1; continue; }
        if (options && av[i][0] == '-' && av[i][1]) { problem(ui_english ? "grep: unsupported option %s. Use -- before a pattern starting with a dash." : "grep: 未支持选项 %s；用 -- 搜索以 - 开头的文字。", av[i]); return 0; }
        options = 0;
        if (!pat) pat = av[i];
        else if (!operand) operand = av[i];
        else { problem(ui_english ? "usage: grep [-F] [--] pattern [file]" : "用法：grep [-F] [--] 匹配式 [文件]"); return 0; }
    }
    if (!pat) { problem(ui_english ? "usage: grep [-F] [--] pattern [file]" : "用法：grep [-F] [--] 匹配式 [文件]"); return 0; }
    const char *s = sh_input_data("grep", operand, input, source);
    if (!s) return 0;
    regex_t rx;
    if (!fixed && regcomp(&rx, pat, REG_NOSUB)) { problem(ui_english ? "grep: invalid regular expression. Use -F for literal text." : "grep: 正则表达式无效。按原文查找可加 -F。"); return 0; }
    int ok = 1;
    while (*s && ok) {
        char line[SH_OUT_CAP];
        size_t n = strcspn(s, "\n");
        memcpy(line, s, n);
        line[n] = 0;
        if (fixed ? strstr(line, pat) != NULL : regexec(&rx, line, 0, NULL, 0) == 0)
            ok = sh_add(o, line) && sh_add(o, "\n");
        s += n + (s[n] != 0);
    }
    if (!fixed) regfree(&rx);
    return ok;
}

static int sh_ends(int argc, char **av, const char *input, int *source, int *follow, int *count, struct sh_output *o)
{
    int last = !strcmp(av[0], "tail"), lines = 10, options = 1;
    const char *operand = NULL;
    for (int i = 1; i < argc; ++i) {
        const char *arg = av[i];
        if (options && !strcmp(arg, "--")) { options = 0; continue; }
        if (options && last && !strcmp(arg, "-f")) { *follow = 1; continue; }
        if (options && !strncmp(arg, "-n", 2)) {
            const char *digits = arg + 2;
            if (!*digits && i + 1 < argc) digits = av[++i];
            if (!*digits || strspn(digits, "0123456789") != strlen(digits)) {
                problem(ui_english ? "%s: -n requires a nonnegative line count" : "%s: -n 需要非负整数", av[0]); return 0;
            }
            unsigned long v = strtoul(digits, NULL, 10);
            lines = v > SH_OUT_CAP ? SH_OUT_CAP : (int)v;
        } else if (options && *arg == '-') { problem(ui_english ? "%s: unsupported option %s" : "%s: 未支持选项 %s", av[0], arg); return 0; }
        else if (!operand) operand = arg;
        else { problem(ui_english ? "usage: %s [-n count] [file]" : "用法：%s [-n 行数] [文件]", av[0]); return 0; }
    }
    const char *s = sh_input_data(av[0], operand, input, source);
    if (!s) return 0;
    if (*follow && (!operand || *source != SH_LOG)) { problem(ui_english ? "tail: in this shell -f follows /workshop/notes/session.log" : "tail: 当前可持续跟随的文件是 /workshop/notes/session.log。"); return 0; }
    *count = lines;
    if (last) {
        int total = 0;
        for (const char *p = s; *p; ++p) if (*p == '\n' || !p[1]) ++total;
        for (int i = lines; i < total; ++i) { s += strcspn(s, "\n"); if (*s) ++s; }
        return sh_add(o, s);
    }
    size_t n = 0;
    while (s[n] && lines--) { n += strcspn(s + n, "\n"); if (s[n]) ++n; }
    memcpy(o->text, s, n);
    o->text[n] = 0; o->len = n;
    return 1;
}

static void sh_lines(const char *data, int source, const char *cmd)
{
    struct trace *t = NULL;
    if (*data && source >= 0 && source != SH_LOG) {
        const char *path = sh_files[source].path;
        const char *ext = strrchr(path,'.');
        t = trace_for(path, ext && !strcmp(ext,".txt"));
        if (t) ++t->reads;
    }
    const char *previous = NULL;
    size_t previous_len = 0;
    int painted = 0, saw_accent = 0, first_text = 1;
    int sorting = !strcmp(cmd,"sort"), searching = !strcmp(cmd,"grep");
    while (*data) {
        char line[SH_OUT_CAP];
        size_t n = strcspn(data, "\n");
        memcpy(line, data, n); line[n] = 0;
        if (source == SH_LOG) play_log_line(line,1);
        else {
            int drawn = 0;
            if (t && !painted && n) {
                if (sorting && previous && previous_len == n && !memcmp(previous,line,n)) {
                    drawn = file_overprint(line,REPEAT_LABEL,0);
                } else if (searching && t->last_write[0] && !strcmp(line,t->last_write)) {
                    if (t->matches++ % 4 == 0) drawn = file_overprint(line,REPEAT_EDGE,0);
                } else if (t->accent && !saw_accent && strstr(line,"é") &&
                           !(searching && t->last_write[0])) {
                    saw_accent = 1;
                    unsigned seen = t->accent_reads++;
                    if (seen < 2 || seen % 5 == 0)
                        drawn = file_overprint(line, !seen && !t->depth ? DROP_ACCENT : SPLIT_ACCENT, t->depth);
                } else if (!t->accent && !sorting && !searching && first_text &&
                           (t->reads % 5 == 2 || (t->reads == 1 && t->depth))) {
                    drawn = file_overprint(line,REPEAT_EDGE,0);
                }
                first_text = 0;
                painted = drawn;
            }
            if (!drawn) emit(line);
        }
        previous = data;
        previous_len = n;
        data += n + (data[n] != 0);
    }
}

static int sh_topic_for(const char *cmd)
{
    static const char *const primary[T_COUNT] = {
        "pwd","ls","cd","..","/","-l","man","cat","less","head","tail",
        "cp","cmp","nano",">",">>","grep","|","cut","wc","sort","uniq","uname","getconf","history","session.log","-f"
    };
    for (int i = 0; i < T_COUNT; ++i) if (!strcmp(cmd, primary[i])) return i;
    if (!strcmp(cmd, "pico")) return T_NANO;
    if (!strcmp(cmd, "sound")) return T_COUNT + 1;
    if (host_tool(cmd) && strcmp(cmd, "uname")) return T_MACHINE;
    if (!strcmp(cmd, "echo")) return T_WRITE;
    if (!strcmp(cmd, "help") || !strcmp(cmd, "hint") || !strcmp(cmd, "guide")) return T_MAN;
    if (!strcmp(cmd, "stty") || !strcmp(cmd, "tput") || !strcmp(cmd, "tty") ||
        !strcmp(cmd, "reset") || !strcmp(cmd, "clear")) return T_COUNT;
    if (!strcmp(cmd, "exit") || !strcmp(cmd, "logout")) return T_COUNT;
    if (!strcmp(cmd, "path")) return T_ABS;
    return -1;
}

static void sh_help(const char *cmd)
{
    if (!cmd) {
        note(ui_english ? "Files    pwd  ls  cd  cp  cmp  nano     Reading    cat  less  head  tail" : "目录与文件  pwd  ls  cd  cp  cmp  nano   阅读  cat  less  head  tail");
        note(ui_english ? "Text     echo  cut  grep  wc  sort  uniq    Terminal    history  tty  stty  tput  clear  reset" : "文本处理    echo  cut  grep  wc  sort  uniq     终端  history  tty  stty  tput  clear  reset");
        note(ui_english ? "System   uname  getconf                Audio      sound status / on / off" : "本机查询    uname   getconf    声音设置    sound status / on / off");
        note(ui_english ? "Type man for the contents, man followed by a command for its page, or hint for your next exercise." : "man 打开手册目录，man 命令 直达章节；hint 查看适合当前目录的下一步。");
        note(ui_english ? "guide off hides automatic hints. guide on restores them. In ordinary shells exit or Ctrl-D ends a session." : "guide off 暂停引导，guide on 恢复。普通 shell 用 exit 或 Ctrl-D 结束会话。");
        return;
    }
    if (!strcmp(cmd,"exit") || !strcmp(cmd,"logout")) { note(ui_english ? "exit asks the current shell to finish. logout is used in a login shell." : "exit 请求结束当前 shell；logout 用于登录 shell。"); return; }
    int t = sh_topic_for(cmd);
    if (t < 0) { problem(ui_english ? "help: %s: unknown command" : "help: %s: 找不到这条命令", cmd); return; }
    const struct chapter *c = topic(t);
    note("%s", c->purpose);
    const char *example = c->example;
    while (*example) {
        size_t n = strcspn(example, "\n");
        example_command("%.*s", (int)n, example);
        example += n + (example[n] != 0);
    }
    note("%s", c->reading);
    note(ui_english ? "For the full exercise, type man %s" : "完整操作示例：man %s", cmd);
    manual_reference(cmd);
}

static int sh_compare_rows(const void *x, const void *y)
{
    return strcmp(*(const char *const *)x, *(const char *const *)y);
}

static int sh_filter(int argc, char **av, const char *input, int *source, struct sh_output *out,
                     unsigned char visited[T_COUNT])
{
    int counting = !strcmp(av[0],"wc"), sorting = !strcmp(av[0],"sort");
    int lines = 0, bytes = 0, words = 0, counts = 0, options = 1;
    const char *file = NULL;
    for (int i = 1; i < argc; ++i) {
        if (options && !strcmp(av[i],"--")) { options = 0; continue; }
        if (options && av[i][0] == '-' && av[i][1]) {
            for (const char *p = av[i] + 1; *p; ++p) {
                if (counting && *p == 'l') lines = 1;
                else if (counting && *p == 'w') words = 1;
                else if (counting && *p == 'c') bytes = 1;
                else if (!counting && !sorting && *p == 'c') counts = 1;
                else { problem(ui_english ? "%s: unsupported option -%c" : "%s: 未支持选项 -%c", av[0], *p); return 0; }
            }
        } else if (file) { problem(ui_english ? "%s: expected one input file" : "%s: 本练习每次接收一个输入文件。", av[0]); return 0; }
        else file = av[i];
    }
    const char *data = sh_input_data(av[0],file,input,source);
    if (!data) return 0;
    if (counting) {
        if (lines && !words && !bytes && *source == SH_INDEX && !strcmp(data,sh_content(SH_INDEX))) visited[T_WC] = 1;
        size_t nl = 0, nw = 0, nb = strlen(data);
        int in_word = 0;
        for (size_t j = 0; j < nb; ) {
            mbstate_t state = {0};
            wchar_t wc;
            size_t k = mbrtowc(&wc,data+j,nb-j,&state);
            if (k == (size_t)-1 || k == (size_t)-2) { wc = (unsigned char)data[j]; k = 1; }
            int space = iswspace((wint_t)wc) != 0;
            nl += wc == L'\n'; nw += !space && !in_word; in_word = !space;
            j += k;
        }
        if (!lines && !words && !bytes) lines = words = bytes = 1;
        size_t values[3] = {nl,nw,nb};
        int wanted[3] = {lines,words,bytes};
        for (int i=0; i<3; ++i) if (wanted[i]) {
            char num[32];
            snprintf(num,sizeof num,"%s%zu",out->len ? " " : "",values[i]);
            sh_add(out,num);
        }
        if (file) { sh_add(out," "); sh_add(out,file); }
        *source = -1; /* A count is newly formatted output, not copied file text. */
        return sh_add(out,"\n");
    }
    char text[SH_OUT_CAP], *rows[SH_OUT_CAP];
    size_t nr = 0;
    strcpy(text, data);
    for (char *p = text; *p;) {
        rows[nr++] = p;
        char *end = strchr(p,'\n');
        if (!end) break;
        *end = 0; p = end + 1;
    }
    if (sorting) {
        qsort(rows,nr,sizeof *rows,sh_compare_rows);
        if (*source == SH_TAGS) visited[T_SORT] = 1;
    } else if (counts && nr) {
        size_t ordered = 1;
        while (ordered < nr && strcmp(rows[ordered-1],rows[ordered]) <= 0) ++ordered;
        if (ordered == nr) visited[T_UNIQ] = 1;
    }
    for (size_t i = 0; i < nr;) {
        size_t end = i + 1;
        if (!sorting) while (end < nr && !strcmp(rows[i],rows[end])) ++end;
        if (counts) {
            char prefix[32];
            snprintf(prefix,sizeof prefix,"%4zu ",end-i);
            if (!sh_add(out,prefix)) return 0;
        }
        if (!sh_add(out,rows[i]) || !sh_add(out,"\n")) return 0;
        i = end;
    }
    return 1;
}
/* POSIX cut's field selection. Mark the set rather than indexing in argument
   order: overlap and out-of-order ranges still emit each field once. */
static int cut_fields(const char *s, unsigned char *keep, size_t max)
{
    while (*s) {
        char *end;
        unsigned long lo = 1, hi;
        if (*s != '-') {
            if (!isdigit((unsigned char)*s)) return 0;
            errno = 0; lo = strtoul(s,&end,10);
            if (!lo || errno == ERANGE) return 0;
            s = end;
        } else if (!isdigit((unsigned char)s[1])) return 0;
        hi = lo;
        if (*s == '-') {
            ++s;
            if (isdigit((unsigned char)*s)) {
                errno = 0; hi = strtoul(s,&end,10); s=end;
                if (errno == ERANGE || hi < lo) return 0;
            } else hi = max;
        }
        if (hi > max) hi = max;
        if (lo <= hi) memset(keep+lo,1,(size_t)(hi-lo+1));
        if (!*s) return 1;
        if (*s != ',' && *s != ' ' && *s != '\t') return 0;
        ++s;
        while (*s == ' ' || *s == '\t') ++s;
    }
    return 0;
}

static int sh_cut(int argc, char **av, const char *input, int *source, struct sh_output *out,
                  unsigned char *took_hours)
{
    const char *fields = NULL, *delim = "\t", *file = NULL;
    int options = 1, suppress = 0;
    for (int i=1;i<argc;++i) {
        const char *arg = av[i];
        if (options && !strcmp(arg,"--")) { options=0; continue; }
        if (options && !strcmp(arg,"-s")) { suppress=1; continue; }
        if (options && (arg[0]=='-' && (arg[1]=='d' || arg[1]=='f'))) {
            const char *value=arg+2;
            if (!*value && i+1<argc) value=av[++i];
            if (arg[1]=='d') delim=value; else fields=value;
        } else if ((options && arg[0]=='-') || file) {
            problem("usage: cut [-s] [-d delimiter] -f fields [file]"); return 0;
        } else file = arg;
    }
    int w;
    size_t dn = strlen(delim);
    if (!dn || (strcmp(delim,"\t") && term_glyph(delim,dn,&w)!=(int)dn)) {
        problem("cut: delimiter must be one character"); return 0;
    }
    unsigned char keep[SH_OUT_CAP+1] = {0};
    if (!fields || !cut_fields(fields,keep,SH_OUT_CAP)) {
        problem("cut: expected a field list such as 1,3-5"); return 0;
    }
    const char *data = sh_input_data("cut",file,input,source);
    if (!data) return 0;
    if (*source==SH_INDEX && !strcmp(delim,":") && keep[1] && !keep[2]) *took_hours=1;
    char line[SH_OUT_CAP];
    while (*data) {
        size_t n = strcspn(data,"\n");
        memcpy(line,data,n); line[n]=0;
        data += n+(data[n]=='\n');
        char *p=line, *sep=strstr(line,delim);
        if (!sep) {
            if (!suppress && (!sh_add(out,p) || !sh_add(out,"\n"))) return 0;
            continue;
        }
        int emitted=0;
        for (size_t field=1;;++field) {
            if (sep) *sep=0;
            if (keep[field]) {
                if ((emitted && !sh_add(out,delim)) || !sh_add(out,p)) return 0;
                emitted=1;
            }
            if (!sep) break;
            p=sep+dn;
            sep=strstr(p,delim);
        }
        if (!sh_add(out,"\n")) return 0;
    }
    return 1;
}

static int nano_open(const char *path);

static int sh_has_line(const char *text, const char *line)
{
    size_t wanted = strlen(line);
    while (*text) {
        size_t n = strcspn(text, "\n");
        if (wanted == n && !memcmp(text, line, n)) return 1;
        text += n + (text[n] != 0);
    }
    return 0;
}

static void command_error(const char *cmd, int argc, char **av)
{
    for (int i=0; sh_commands[i]; ++i) {
        if (!strcmp(cmd,sh_commands[i])) {
            problem(ui_english ? "%s: unexpected arguments" : "%s: 这条命令后面多了或少了内容",cmd);
            if (guide_enabled && sh_topic_for(cmd)>=0)
                note(ui_english ? "The shell found %s. Check what follows its name with help %s. After reading that example, press Up twice to edit the line you were trying."
                                : "shell 认出了 %s。输入 help %s，看看命令名后面需要哪些参数。读完示例后按两次 ↑ 就能调回你刚才那行修改。",cmd,cmd);
            return;
        }
    }
    problem(ui_english ? "%s: command not found" : "%s: 找不到这条命令",cmd);
    if (!guide_enabled) return;
    for (int a=0; a+1<argc; ++a) {
        size_t len = strlen(av[a]);
        if (!len || !strchr("$%#",av[a][len-1]) || (a && !strchr(cmd,'@'))) continue;
        for (int i=0; sh_commands[i]; ++i) {
            if (strcmp(av[a+1],sh_commands[i])) continue;
            note(ui_english ? "It looks as though the prompt was copied along with the command. The command starts at %s. Press Up, remove the characters before %s, keep the arguments, then press Return."
                            : "看起来连示例前面的提示符也复制进来了。命令从 %s 开始。按 ↑ 找回原行，删掉 %s 前的提示符和空格，保留后面的参数，再按回车。",av[a+1],av[a+1]);
            return;
        }
    }
    if (strstr(cmd,"　") || strstr(cmd,"｜") || strstr(cmd,"－") || strstr(cmd,"／")) {
        note(ui_english ? "Use a regular space and half-width punctuation in commands. Press Up to edit this line."
                        : "命令之间的空格和符号要用半角。可以切到英文输入，按上方向键取回这一行再改。");
        return;
    }
    for (int i=0; sh_commands[i]; ++i) {
        size_t n=strlen(sh_commands[i]);
        if (cmd[0] && strchr("$%#",cmd[0]) && !strcmp(cmd+1,sh_commands[i])) {
            note(ui_english ? "The command name is %s. If you copied the prompt too, press Up and remove the leading %c. Keep the rest of the line and press Return."
                            : "命令名是 %s。如果连提示符也复制进来了，按 ↑ 调回原行，删掉开头的 %c，保留后面的内容再按回车。",sh_commands[i],cmd[0]);
            return;
        }
        if (!strcasecmp(cmd,sh_commands[i])) {
            note(ui_english ? "Command names are case-sensitive. This shell knows %s in lowercase. If that is the command you wanted, press Up, change its spelling and press Return."
                            : "命令名区分大小写。这里有一条小写的 %s 命令。如果你要用的是它，按 ↑ 调回原行，把命令名改成小写再按回车。",sh_commands[i]);
            return;
        }
        if (!strncmp(cmd,sh_commands[i],n) && cmd[n] &&
            (cmd[n]=='-' || sh_resolve(cmd+n).id>=0)) {
            note(ui_english ? "The shell read %s as one name. If you meant the command %s, press Up and insert a space between %s and %s. Leave the other arguments in place and press Return."
                            : "shell 把 %s 当作一个完整名字来找。如果你想用 %s，按 ↑ 调回原行，在 %s 和 %s 之间插入一个空格，保留其余参数，再按回车。",cmd,sh_commands[i],sh_commands[i],cmd+n);
            return;
        }
    }
    note(ui_english ? "Press Up to edit the line you just sent, or type hint to see the example again."
                    : "按上方向键可以找回刚才的一行。也可以输入 hint，再看一遍示例。");
}

/* The command itself ran successfully. Only comment on a near miss when
   the learner used the tool for the current exercise. Other commands are
   ordinary exploration, and keep their usual shell output. */
static void practice_retry(int stage, int empty, int redir)
{
    const char *en, *zh;
    switch (stage) {
    case T_LS: en="That lists a different place. Look inside /workshop for notes and readme.txt."; zh="你列出了另一处的内容。这次想找的 notes 和 readme.txt 都在 /workshop 里。"; break;
    case T_CD: case T_UP: case T_ABS:
        note(ui_english ? "The change worked. You are in %s now." : "目录已经切换。你现在在 %s。",shell_cwd());
        en=stage==T_UP?"For this move, use the two dots to reach a parent folder.":stage==T_ABS?"This time, start the folder address with /.":"The reminders are in the notes folder.";
        zh=stage==T_UP?"这次试试用两个点走到上一层。":stage==T_ABS?"这次从最前面的 / 开始写出文件夹的完整地址。":"这次要找的备忘放在 notes 文件夹里。"; break;
    case T_DETAIL: en="The listing ran. To see the hidden .format file alongside its details, use both a and l."; zh="清单已经列出来了。要让隐藏的 .format 和它的详细信息一起出现，选项里需要 a 和 l。"; break;
    case T_CAT: en="You have read a file. Try the reminders in index.txt for this example."; zh="你已经会读文件了。这次要找的几条备忘在 index.txt 里。"; break;
    case T_HEAD: en="You used head to read from the beginning. Ask for the first two lines of index.txt with -n 2."; zh="head 已经从开头读了。要恰好看到 index.txt 的前两行，在 -n 后写 2。"; break;
    case T_TAIL: en="You used tail to read from the end. Use -n 1 to isolate the last reminder in index.txt."; zh="tail 已经从末尾取了内容。给 index.txt 加上 -n 1，就只留下最后一条备忘。"; break;
    case T_CP: en="The copy worked. For the editable reminders, put index.txt first and your new name second."; zh="复制成功了。要做备忘的草稿，把 index.txt 写在前面，给副本取的名字写在后面。"; break;
    case T_CMP: en="Those files were compared. Try comparing index.txt with the draft you copied."; zh="刚才那两个文件已经比较过了。这次把 index.txt 和你刚复制的草稿放在一起比较。"; break;
    case T_NANO:
        if (edited_draft==sh_draft && edited_draft>=0) return;
        en="You are back at the shell. To keep an edit in your draft, type a note, press Ctrl-O, confirm the filename with Return, then press Ctrl-X.";
        zh="你已经回到命令行了。这次还没把修改写进练习草稿。再打开它，写一句话，按 Ctrl+O、回车确认文件名，再按 Ctrl+X。"; break;
    case T_WRITE: en="echo supplied text. One > sends its output to a file."; zh="echo 已经给出了文字。想把这行存到文件里，使用一个 >。"; break;
    case T_APPEND:
        if (redir==SH_WRITE) {
            en="One > replaced the file’s contents. Two adjacent signs, >>, keep what is there and add the next line.";
            zh="刚才一个 > 已经替换了目标文件的内容。下次把两个 > 连在一起写成 >>，原有内容就会保留，新句子会加在末尾。";
        } else { en="To keep the new line in your draft, put >> before the draft’s name."; zh="要把新句子留在草稿末尾，在草稿名的前面写 >>。"; }
        break;
    case T_GREP:
        en=empty?"grep ran and found no matching line. Try a word exactly as you wrote it in your draft.":"grep found a line. Now look for the particular line you added to your draft.";
        zh=empty?"grep 已经查过，这次没有匹配的行。试试草稿中你亲手写过的一个词，字母大小写也要一致。":"grep 找到了文字。这次再找找你亲手追加到草稿里的那一行。"; break;
    case T_PIPE: en="The first command works. Add | and the command that should receive its output."; zh="左边这条命令可以用了。接上竖线 |，再写负责接收这些文字的命令。"; break;
    case T_CUT: en="cut read the text. The hour is to the left of the colon, so select field 1 using : as the separator."; zh="cut 已经读到了文字。小时数在冒号左边，用冒号作分隔符，再取第 1 栏。"; break;
    case T_WC: en="wc counted the input. To get just the number of reminders in index.txt, use -l (lowercase L)."; zh="wc 已经做了统计。要只看 index.txt 里有几条备忘，选 -l，最后是小写的 L。"; break;
    case T_SORT: en="The lines were sorted. The repeated labels for this exercise are in tags.txt."; zh="刚才的文字已经排好序了。这次要整理的重复标签在 tags.txt 里。"; break;
    case T_UNIQ: en="uniq groups neighbours. Sort the labels first, then add -c to print a count beside each group."; zh="uniq 只把挨在一起的相同行看成一组。先把标签排序，再给 uniq 加 -c，每组旁边就有个数了。"; break;
    case T_SYSTEM: en="uname can return both pieces together. Use s for the kernel name and m for the machine."; zh="uname 可以一次回答两件事。s 取内核名称，m 取机器架构，把两个选项合在一起试试。"; break;
    case T_HISTORY: en="You opened the history. Pipe it to tail and ask for the five most recent entries."; zh="历史记录已经找到了。把它交给 tail，再取最近五条。"; break;
    case T_LOG: en="The log still shows the last snapshot’s words. Print a short phrase of your own, then look for it here."; zh="又读到刚才的记录了。先打印一句自己的话，再来这里找它。"; break;
    default: return;
    }
    retry_lesson=stage;
    note("%s",ui_english ? en : zh);
    const char *example=strstr(hint(),"\n  ");
    if (example) example_command("%.*s",(int)strcspn(example+3,"\n"),example+3);
}

static void shell_run(const char *line)
{
    struct sh_input in;
    if (!sh_lex(line, &in) || !in.n) return;
    int end = in.n, redir = 0, piped = 0;
    const char *destination = NULL;
    if (end >= 2 && (in.v[end - 2].type == SH_WRITE || in.v[end - 2].type == SH_APPEND) &&
        in.v[end - 1].type == SH_WORD) {
        redir = in.v[end - 2].type;
        destination = in.v[end - 1].s;
        end -= 2;
    }
    if (!end || in.v[end - 1].type != SH_WORD) { problem(ui_english ? "missing command or filename. Type help for examples." : "缺少命令或文件名。输入 help 查看写法。"); return; }
    for (int i = 0; i < end; ++i) {
        if (in.v[i].type == SH_PIPE) piped = 1;
        if (in.v[i].type != SH_WORD && (in.v[i].type != SH_PIPE || i == 0 || in.v[i - 1].type != SH_WORD)) {
            problem(ui_english ? "a pipe needs a command on both sides. Put output redirection at the end." : "管道两边各写一条命令；输出重定向放在末尾。"); return;
        }
    }
    struct sh_output streams[2] = { { "", 0 }, { "", 0 } };
    int result = 0, source = -1, write_id = -1, listed = -1, copied = 0, filtered = 0, follow = 0;
    const char *first = in.v[0].s, *last_cmd=first;
    int old_draft_readback = edited_draft;
    int previous_dir = sh_here, detailed = 0, compared = 0, inspected = 0, stages = 0;
    int line_count = 0, tried_current = 0;
    unsigned char visited[T_COUNT] = {0};
    for (int start = 0; start < end;) {
        ++stages;
        char *av[48];
        int i = start, argc = 0;
        while (i < end && in.v[i].type == SH_WORD) av[argc++] = in.v[i++].s;
        const char *input = start ? streams[result].text : NULL;
        result = !result;
        struct sh_output *out = &streams[result];
        out->len = 0; out->text[0] = 0;
        const char *cmd = av[0];
        last_cmd=cmd;
        if (lesson<T_COUNT && sh_topic_for(cmd)==lesson) tried_current=1;
        if ((lesson==T_UP || lesson==T_ABS) && !strcmp(cmd,"cd")) tried_current=1;
        if ((lesson==T_DETAIL && !strcmp(cmd,"ls")) || (lesson==T_APPEND && !strcmp(cmd,"echo")) ||
            (lesson==T_PIPE && !strcmp(cmd,"cat"))) tried_current=1;
        int chained = start || i < end;
        if (!strcmp(cmd,"cut")) {
            if (!sh_cut(argc,av,input,&source,out,&visited[T_CUT])) return;
        } else if (!strcmp(cmd, "grep")) {
            if (!sh_grep(argc, av, input, &source, out)) return;
            filtered = 1;
        } else if (!strcmp(cmd, "wc") || !strcmp(cmd, "sort") || !strcmp(cmd, "uniq")) {
            if (!sh_filter(argc,av,input,&source,out,visited)) return;
        } else if (host_tool(cmd)) {
            if (start) { problem(ui_english ? "%s takes no pipeline input." : "%s 不读取管道输入。",cmd); return; }
            if (!host_query(argc,av,out)) return;
            if (!strcmp(cmd,"uname")) {
                int kernel=0, machine=0;
                for (int j=1;j<argc;++j) if (av[j][0]=='-') {
                    if (strchr(av[j],'s') || strchr(av[j],'a')) kernel=1;
                    if (strchr(av[j],'m') || strchr(av[j],'a')) machine=1;
                }
                if (kernel && machine) visited[T_SYSTEM]=1;
            } else visited[T_MACHINE]=1;
        } else if (!strcmp(cmd,"sound")) {
            if (chained || redir) { problem("sound [status | on | native | bell | off]"); return; }
            if (!sound_command(argc,av,out)) return;
        } else if (!strcmp(cmd,"stty") || !strcmp(cmd,"tput") || !strcmp(cmd,"tty") || !strcmp(cmd,"reset")) {
            if (start || (!strcmp(cmd,"reset") && (chained || redir))) { problem(ui_english ? "%s: run this command directly at the prompt" : "%s: 请直接运行这条命令。",cmd); return; }
            if (!terminal_builtin(argc,av,out)) return;
            if (strcmp(cmd,"reset")) inspected = 1;
        } else if (!strcmp(cmd, "head") || !strcmp(cmd, "tail")) {
            if (!sh_ends(argc,av,input,&source,&follow,&line_count,out)) return;
            if (!follow && source == SH_INDEX) {
                if (!strcmp(cmd,"head") && line_count==2) visited[T_HEAD] = 1;
                if (!strcmp(cmd,"tail") && line_count==1) visited[T_TAIL] = 1;
            }
            if (follow && (i < end || redir)) { problem(ui_english ? "tail: display the followed log directly in the terminal" : "跟随会话日志时请让输出直接显示在终端。"); return; }
        } else if (!strcmp(cmd, "cat")) {
            if (argc > 2) { problem(ui_english ? "usage: cat [file]" : "用法：cat [文件]"); return; }
            const char *s = sh_input_data(cmd, argc == 2 ? av[1] : NULL, input, &source);
            if (!s || !sh_add(out, s)) return;
            if (source == SH_INDEX) visited[T_CAT] = 1;
        } else if (start) { problem(ui_english ? "pipe output into cat, cut, grep, head, tail, wc, sort or uniq" : "管道下游可用 cat、cut、grep、head、tail、wc、sort 或 uniq。"); return; }
        else if ((!strcmp(cmd,"whoami") || !strcmp(cmd,"hostname")) && argc == 1) {
            sh_add(out,!strcmp(cmd,"whoami") ? style_user : style_host);
            sh_add(out,"\n");
        } else if (!strcmp(cmd, "pwd")) {
            if (argc != 1) { problem(ui_english ? "usage: pwd" : "用法：pwd"); return; }
            sh_add(out, shell_cwd()); sh_add(out, "\n");
        } else if (!strcmp(cmd, "ls")) {
            if (!sh_list(argc, av, out, &listed, !piped && !redir, &detailed)) return;
        } else if (!strcmp(cmd, "echo")) {
            for (int a = 1; a < argc; ++a) {
                if (a > 1) sh_add(out, " ");
                sh_add(out, av[a]);
            }
            sh_add(out, "\n");
        } else if (!strcmp(cmd, "history") && argc == 1) {
            char item[1100];
            for (int j = 0; edit_history_line(j, item, sizeof item); ++j)
                if (!sh_add(out, item) || !sh_add(out, "\n")) return;
        } else if (!strcmp(cmd, "cmp")) {
            if (argc != 3) { problem(ui_english ? "usage: cmp file1 file2" : "用法：cmp 文件1 文件2"); return; }
            int a = sh_readable(cmd, av[1]), b = sh_readable(cmd, av[2]);
            if (a < 0 || b < 0) return;
            compared = ((a == SH_INDEX && b == sh_draft) || (b == SH_INDEX && a == sh_draft));
            const char *x = sh_content(a), *y = sh_content(b);
            size_t k = 0, row = 1;
            while (x[k] && x[k] == y[k]) { if (x[k++] == '\n') ++row; }
            if (x[k] != y[k]) {
                if (!x[k] || !y[k]) problem("cmp: EOF on %s", x[k] ? av[2] : av[1]);
                else {
                    char difference[1200];
                    snprintf(difference, sizeof difference, "%s %s differ: char %zu, line %zu\n",
                             av[1], av[2], k + 1, row);
                    sh_add(out, difference);
                }
            }
        } else if (chained || redir) { problem(ui_english ? "%s: run this command directly at the prompt" : "%s: 请直接运行这条命令。", cmd); return; }
        else if (!strcmp(cmd, "cd")) {
            if (argc > 2) { problem(ui_english ? "usage: cd [directory]" : "用法：cd [目录]"); return; }
            int dir = argc == 1 ? SH_HOME : sh_resolve(av[1]).id;
            if (dir < 0) { problem(ui_english ? "cd: %s: No such file or directory" : "cd: %s: 没有这个目录", av[1]); path_hint(av[1]); return; }
            if (!sh_files[dir].directory) { problem(ui_english ? "cd: %s: Not a directory" : "cd: %s: 不是目录", av[1]); path_hint(av[1]); return; }
            sh_here = dir;
            if (dir == SH_NOTES) visited[T_CD] = 1;
            if (argc == 2 && dir == SH_NOTES && av[1][0] == '/') visited[T_ABS] = 1;
            if (argc == 2 && previous_dir != dir && (!strcmp(av[1],"..") ||
                (strlen(av[1]) >= 3 && !strcmp(av[1]+strlen(av[1])-3, "/..")))) visited[T_UP] = 1;
        } else if (!strcmp(cmd, "cp")) {
            if (argc != 3) { problem(ui_english ? "usage: cp source destination" : "用法：cp 来源 目的地"); return; }
            int original = sh_readable(cmd, av[1]);
            if (original < 0) return;
            struct sh_path p = sh_resolve(av[2]);
            if (p.id >= 0 && sh_files[p.id].directory) {
                p.parent = p.id;
                snprintf(p.leaf, sizeof p.leaf, "%s", sh_files[original].name);
                p.id = sh_child(p.parent, p.leaf);
            }
            if (p.id == original) { problem(ui_english ? "cp: source and destination are the same file" : "cp: 来源和目的地是同一个文件"); return; }
            write_id = sh_store(p, sh_content(original), 0);
            if (write_id < 0) return;
            copied_file(sh_files[original].path, sh_files[write_id].path);
            copied = original == SH_INDEX;
        } else if (!strcmp(cmd,"nano") || !strcmp(cmd,"pico")) {
            if (argc>2) { problem(ui_english?"usage: %s [file]":"用法：%s [文件]",cmd); return; }
            if (nano_open(argc==1 ? NULL : av[1])) edited_draft = sh_draft;
        } else if (!strcmp(cmd,"man") && argc <= 2) {
            int chapter = argc == 1 ? -1 : sh_topic_for(av[1]);
            if (argc == 2 && chapter < 0) { problem(ui_english ? "man: no manual entry for %s" : "man: %s: 找不到手册页", av[1]); return; }
            manual_open(chapter);
            visited[T_MAN] = 1;
        } else if (!strcmp(cmd,"less") && argc == 2) {
            int id = sh_readable(cmd,av[1]);
            if (id < 0) return;
            pager_open(sh_files[id].path,sh_content(id));
            visited[T_LESS] = 1;
            if (id == edited_draft && id == sh_draft) visited[T_NANO] = 1;
        } else if (!strcmp(cmd, "hint") && argc == 1) { show_hint(); return; }
        else if (!strcmp(cmd, "help") && argc <= 2) { sh_help(argc == 1 ? NULL : av[1]); return; }
        else if (!strcmp(cmd, "guide")) {
            if (argc != 2 || (strcmp(av[1], "on") && strcmp(av[1], "off"))) {
                note(ui_english ? "Use guide off to hide automatic hints or guide on to restore them." : "guide off 暂停自动提示，guide on 恢复。"); return;
            }
            guide_enabled = !strcmp(av[1], "on");
            retry_lesson = -1;
            if (guide_enabled) show_hint();
            else note(ui_english ? "Automatic hints are off. Type hint for the next exercise." : "已暂停自动提示。输入 hint 可查看下一步。");
            return;
        }
        else if (!strcmp(cmd, "clear") && argc == 1) { clear_display(); return; }
        else if (!strcmp(cmd,"exit") || !strcmp(cmd,"logout")) {
            if (argc > 2 || (argc == 2 && (!av[1][0] || strspn(av[1], "0123456789") != strlen(av[1])))) {
                problem(ui_english ? "usage: %s [exit_status]" : "用法：%s [退出状态数字]", cmd); return;
            }
            final_reader(cmd,0,0); return;
        }
        else { command_error(cmd,argc,av); return; }
        start = i + 1;
    }
    struct sh_output *out = &streams[result];
    if (redir) {
        struct sh_path p = sh_resolve(destination);
        if (source >= 0 && p.id == source) { problem(ui_english ? "%s: input and output are the same file" : "%s: 输入和输出是同一个文件，请换一个目的地。", destination); return; }
        write_id = sh_store(p, out->text, redir == SH_APPEND);
        if (write_id < 0) return;
        if (redir == SH_WRITE) overwritten_file(sh_files[write_id].path);
        remember_write(sh_files[write_id].path,out->text,out->len);
    } else sh_lines(out->text, source, last_cmd);

    if (!strcmp(first,"pwd") && !redir && !piped) visited[T_PWD] = 1;
    if (listed >= 0 && !redir) {
        if (listed==SH_HOME) visited[T_LS] = 1;
        if (listed==SH_NOTES && detailed) visited[T_DETAIL] = 1;
    }
    if (copied) {
        edited_draft = -1;
        if (write_id == sh_draft) sh_mark[0] = 0;
        sh_draft = write_id;
        visited[T_CP] = 1;
    }
    if (host_tool(first) && !redir && !piped && out->len) host_afterimage(out->text);
    if (compared) visited[T_CMP] = 1;
    if (source >= 0 && source == edited_draft && source == sh_draft && !redir && !piped &&
        (!strcmp(first,"cat") || !strcmp(first,"head") || !strcmp(first,"tail"))) visited[T_NANO] = 1;
    if (redir == SH_WRITE && write_id == edited_draft) edited_draft = -1;
    if (redir == SH_WRITE) visited[T_WRITE] = 1;
    if (redir == SH_APPEND && !piped && !strcmp(first,"echo") && out->len > 1 &&
        (write_id == sh_draft || sh_draft < 0)) {
        sh_draft = write_id;
        memcpy(sh_mark,out->text,out->len - 1);
        sh_mark[out->len - 1] = 0;
        visited[T_APPEND] = 1;
    }
    if (filtered && !redir && source == sh_draft && sh_draft >= 0 && sh_mark[0] &&
        sh_has_line(out->text,sh_mark)) visited[T_GREP] = 1;
    if (piped) visited[T_PIPE] = 1;
    if (!strcmp(first,"history") && !strcmp(last_cmd,"tail") && piped && line_count==5) visited[T_HISTORY]=1;
    int old_observation = log_observation;
    if (source == SH_LOG && !redir) {
        if (log_observation == 2 || follow) {
            log_observation = 3;
            visited[T_LOG] = 1;
        } else if (!log_observation) log_observation = 1;
    } else if (log_observation == 1 && !redir && out->len && source != SH_LOG) {
        log_observation = 2;
        snprintf(log_witness,sizeof log_witness,"%s",recording[(next_row-1)%SESSION_ROWS]);
    }
    if (follow) visited[T_FOLLOW] = 1;
    if (stages >= 3) complex_pipeline = 1;
    if (inspected) queried_terminal = 1;
    int prev = lesson;
    for (int j = 0; j < T_COUNT; ++j) if (visited[j]) learned[j] = 1;
    /* If the editable exercise sheet was replaced, the search exercise
       needs another line of the reader's own text. */
    if (sh_draft >= 0 && learned[T_APPEND] && !learned[T_GREP] &&
        !sh_has_line(sh_files[sh_draft].data,sh_mark)) {
        learned[T_APPEND] = 0;
        sh_mark[0] = 0;
    }
    lesson = 0;
    while (lesson < T_COUNT && learned[lesson]) ++lesson;
    if (follow) { capture_follow(sh_files[SH_LOG].path); return; }
    if (stages >= 3 && !redir && out->len) {
        /* The last stage completes normally. Its final cells remain under
           the rightmost pipe in the operator's command line. */
        const char *bar = strrchr(line, '|');
        if (bar) margin_echo(last_ink(), ed_cells(style_prompt_text(), strlen(style_prompt_text())) + 1 +
                             ed_cells(line, (size_t)(bar - line)), experience());
    }
    if (guide_enabled) {
        int log_changed=lesson==T_LOG && old_observation!=log_observation;
        int saved=lesson==T_NANO && old_draft_readback!=edited_draft;
        if (lesson>prev && visited[prev]) {
            confirmed_step(prev,retry_lesson==prev);
            retry_lesson=-1;
        }
        else if (log_changed && log_observation==1)
            note(ui_english ? "You found the record of what just appeared on your screen." : "找到了。刚才屏幕上出现过的文字，在日志里也能读到。");
        if (lesson!=prev || log_changed || saved) show_hint();
        else if (tried_current || (lesson==T_LOG && source==SH_LOG && log_observation==1))
            practice_retry(lesson,out->len==0,redir);
    }
}
/* OSC 7 describes a directory in a particular filesystem. Using a different
   authority keeps the virtual volume separate from paths on the host. */
static char real_directory[PATH_MAX], real_host[256];
static char current_directory[SH_PATH], previous_directory[SH_PATH];
static int location_sent, location_lag;

static void directory_url(const char *host, const char *path)
{
    printf("\033]7;file://%s", host);
    for (const unsigned char *p = (const unsigned char *)path; *p; ++p) {
        if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') ||
            (*p >= '0' && *p <= '9') || strchr("/._~-", *p)) putchar(*p);
        else printf("%%%02X", (unsigned)*p);
    }
    putchar('\a');  /* OSC terminator, silent even when the bell is enabled */
}

static void resume_directory(void)
{
    if (location_sent) directory_url("workshop.invalid", current_directory);
}

static void restore_directory(void)
{
    if (location_sent) directory_url(real_host, real_directory);
}

static void publish_directory(int previous)
{
    if (frontend == FE_ANSI || !real_directory[0]) return;
    const char *cwd = shell_cwd();
    int changed = strcmp(cwd, current_directory) != 0;
    if (changed) {
        snprintf(previous_directory, sizeof previous_directory, "%s",
                 current_directory[0] ? current_directory : cwd);
        snprintf(current_directory, sizeof current_directory, "%s", cwd);
    }
    if (previous || changed || location_lag || !location_sent) {
        directory_url("workshop.invalid", previous ? previous_directory : current_directory);
        location_lag = previous;
        location_sent = 1;
    }
}

static struct winsize old_window;
static unsigned short requested_cols;
static int64_t window_deadline;
static int nudged;

/* Release only the geometry we actually requested. A later manual resize wins. */
static void restore_window(void)
{
    if (!requested_cols) return;
    struct winsize now = dimensions();
    if (now.ws_row == old_window.ws_row &&
        (now.ws_col == requested_cols || now.ws_col == old_window.ws_col)) {
        printf("\033[8;%u;%ut", (unsigned)old_window.ws_row, (unsigned)old_window.ws_col);
        fflush(stdout);
    }
    requested_cols = 0;
}

static void window_tick(void)
{
    if (requested_cols && monotonic_ms() >= window_deadline) restore_window();
}

static void slip_window(void)
{
    if (!apple_terminal || nudged || requested_cols) return;
    old_window = dimensions();
    if (old_window.ws_col < 54 || old_window.ws_row < 12) return;
    requested_cols = (unsigned short)(old_window.ws_col - 2);
    window_deadline = monotonic_ms() + 850;
    nudged = 1;
    printf("\033[8;%u;%ut", (unsigned)old_window.ws_row, (unsigned)requested_cols);
    fflush(stdout);
}

static int agitation(int kind)
{
    /* Measure clustered control gestures, never the speed of text entry. */
    static struct { int count; int64_t last, cooldown; } burst[4];
    int64_t now = monotonic_ms();
    if (experience() < 1 || now < burst[kind].cooldown) return 0;
    int interval = kind == 2 ? 270 : kind == 3 ? 600 : 650;
    burst[kind].count = now - burst[kind].last <= interval ? burst[kind].count + 1 : 1;
    burst[kind].last = now;
    if (burst[kind].count < (kind == 2 ? 5 : 3)) return 0;
    burst[kind].count = 0;
    burst[kind].cooldown = now + 1300;
    if (experience() >= 2 && !alt_screen) sound_event();
    return 1;
}

static const char *last_ink(void)
{
    /* A cancellation should bring back the line the operator tried to erase. */
    for (unsigned long i = 1; i <= next_row && i < 12; ++i) {
        const char *s = recording[(next_row - i) % SESSION_ROWS];
        if (*s && strcmp(s, "^C")) return s;
    }
    return shell_cwd();
}

static void margin_echo(const char *line, int column, int strength)
{
    struct winsize w = dimensions();
    if (w.ws_col < 18 || w.ws_row < 3) return;
    if (column > (int)w.ws_col - 9) column = (int)w.ws_col - 9;
    if (column < 2) column = 2;
    const char *word = end_fragment(line, 5);
    printf("\0337\033[1A\033[%dG%s", column,
           color ? "\033[38;5;73m" : "\033[2m");
    fputs(word, stdout);
    if (strength > 1) {
        fputs(color ? "\033[48;5;53;38;5;174m" : "\033[7m", stdout);
        fputs(end_fragment(line, 2), stdout);
    }
    fputs("\033[0m\0338", stdout);
    fflush(stdout);
}

static void interrupt_echo(const char *reason)
{
    int depth = experience(), repeated = agitation(1);
    if (!depth) return;
    const char *line = last_ink();
    int column = screen_cols() - (int)strlen(reason) - (repeated ? 16 : 9);
    margin_echo(line, column, depth + repeated);
    if (repeated || depth >= 3) {
        snprintf(phosphor, sizeof phosphor, "%s", end_fragment(line, 6));
        publish_directory(1);
    }
}

static int terminal_builtin(int argc, char **av, struct sh_output *out)
{
    struct winsize w = dimensions();
    const char *cmd = av[0];
    char s[128];
    if (!strcmp(cmd, "stty") && argc == 2 && !strcmp(av[1], "size"))
        snprintf(s, sizeof s, "%u %u\n", (unsigned)w.ws_row, (unsigned)w.ws_col);
    else if (!strcmp(cmd, "tput") && argc == 2 &&
             (!strcmp(av[1], "cols") || !strcmp(av[1], "lines")))
        snprintf(s, sizeof s, "%u\n", (unsigned)(!strcmp(av[1], "cols") ? w.ws_col : w.ws_row));
    else if (!strcmp(cmd, "tty") && argc == 1) {
        const char *name = ttyname(STDIN_FILENO);
        snprintf(s, sizeof s, "%s\n", name ? name : "not a tty");
    } else if (!strcmp(cmd, "reset") && argc == 1) {
        if (experience() >= 2)
            snprintf(phosphor, sizeof phosphor, "%s", end_fragment(last_ink(), 5));
        clear_display();
        return 1;
    } else {
        problem(ui_english ? "%s: see help %s for available options" : "%s: 用 help %s 查看练习终端支持的用法。", cmd, cmd);
        return 0;
    }
    return sh_add(out, s);
}
/* A one-line editor on the primary screen. The terminal owns scrollback. */
enum { ED_BYTES = 1024, ED_HISTORY = 64 };
static char ed_history[ED_HISTORY][ED_BYTES];
static unsigned long ed_serial;
static int ed_count;

static int edit_history_line(int index, char *out, size_t cap)
{
    if (index >= ed_count) return 0;
    unsigned long number = ed_serial - (unsigned long)ed_count + (unsigned long)index;
    snprintf(out, cap, "%5lu  %s", number + 1, ed_history[number % ED_HISTORY]);
    return 1;
}

struct ed_line {
    char *s;
    size_t cap, len, pos;
    int columns, end_column, entire;
};

static size_t ed_forward(const char *s, size_t p, size_t n)
{
    if (p < n) {
        ++p;
        while (p < n && ((unsigned char)s[p] & 0xc0) == 0x80) ++p;
    }
    return p;
}

static size_t ed_back(const char *s, size_t p)
{
    if (p) {
        --p;
        while (p && ((unsigned char)s[p] & 0xc0) == 0x80) --p;
    }
    return p;
}

static int ed_cells(const char *s, size_t n)
{
    int total = 0;
    for (size_t i = 0; i < n;) {
        int w;
        int k = term_glyph(s + i, n - i, &w);
        i += k > 0 ? (size_t)k : 1;
        total += k > 0 ? w : 1;
    }
    return total;
}

static void ed_prompt(void)
{
    (void)style_prompt_text();
    fputs(style_painted, stdout);
}

static void ed_paint(struct ed_line *e)
{
    const char *prompt = style_prompt_text();
    int w = screen_cols(), room = w > 2 ? w - 1 : 1;
    int prefix = ed_cells(prompt, strlen(prompt));
    fputc('\r', stdout);
    if (prefix + 2 < room) ed_prompt();
    else if (room >= 3) { fputs("$ ", stdout); prefix = 2; }
    else prefix = 0;
    room -= prefix;

    size_t first = 0;
    int before = ed_cells(e->s, e->pos);
    while (first < e->pos && before >= room) {
        size_t next = ed_forward(e->s, first, e->len);
        before -= ed_cells(e->s + first, next - first);
        first = next;
    }
    int used = 0;
    size_t last = first;
    while (last < e->len) {
        int cells;
        int bytes = term_glyph(e->s + last, e->len - last, &cells);
        if (bytes <= 0 || used + cells > room) break;
        used += cells;
        last += (size_t)bytes;
    }
    fwrite(e->s + first, 1, last - first, stdout);
    fputs("\033[K", stdout);
    if (used > before) printf("\033[%dD", used - before);
    e->columns = w;
    e->entire = first == 0 && last == e->len &&
                prefix == ed_cells(prompt, strlen(prompt));
    e->end_column = prefix + used;
    fflush(stdout);
}

/* Commit a clipped line in full so that copy, selection and scrolling work. */
static void ed_finish_row(struct ed_line *e, const char *suffix)
{
    if (!e->entire || (suffix[0] && e->pos != e->len)) {
        fputs("\r\033[K", stdout);
        ed_prompt();
        fwrite(e->s, 1, e->len, stdout);
    }
    fputs(suffix, stdout);
    fputs("\r\n", stdout);
    fflush(stdout);
}

static int ed_replace(struct ed_line *e, size_t from, size_t to, const char *s, size_t n)
{
    if (e->len - (to - from) + n >= e->cap) return 0;
    memmove(e->s + from + n, e->s + to, e->len - to + 1);
    memcpy(e->s + from, s, n);
    e->len += n;
    e->len -= to - from;
    e->pos = from + n;
    return 1;
}

static int ed_break(char c)
{
    return c == ' ' || c == '\t' || c == '|' || c == '>' || c == '<';
}

static void ed_tab(struct ed_line *e)
{
    char prefix[ED_BYTES], match[ED_BYTES], escaped[ED_BYTES];
    size_t start = 0, plen = 0;
    int command = 1, in_word = 0, escape = 0;
    char quote = 0;
    /* Decode the word the way the exercise shell sees it. */
    for (size_t i = 0; i < e->pos; ++i) {
        char c = e->s[i];
        if (!escape && !quote && ed_break(c)) {
            if (in_word) command = 0;
            if (c == '|') command = 1;
            if (c == '<' || c == '>') command = 0;
            in_word = 0; start = i + 1; plen = 0;
            continue;
        }
        in_word = 1;
        if (escape) { prefix[plen++] = c; escape = 0; }
        else if (c == '\\' && quote != '\'') escape = 1;
        else if (quote && c == quote) quote = 0;
        else if (!quote && (c == '\'' || c == '"')) quote = c;
        else prefix[plen++] = c;
    }
    prefix[plen] = 0;
    size_t stop = e->pos;
    while (stop < e->len) {
        char c = e->s[stop];
        if (!escape && !quote && ed_break(c)) break;
        if (escape) escape = 0;
        else if (c == '\\' && quote != '\'') escape = 1;
        else if (quote && c == quote) quote = 0;
        else if (!quote && (c == '\'' || c == '"')) quote = c;
        ++stop;
    }

    const char *candidate = completion(prefix, command, 0);
    if (!candidate) return;
    snprintf(match, sizeof match, "%s", candidate);
    size_t common = strlen(match);
    int count = 1;
    while ((candidate = completion(prefix, command, count)) != NULL) {
        size_t i = 0;
        while (i < common && match[i] == candidate[i]) ++i;
        while (i && ((unsigned char)match[i] & 0xc0) == 0x80) --i;
        common = i;
        ++count;
    }
    if (count > 1 && common <= plen) {
        ed_finish_row(e, "");
        int column = 0;
        for (int i = 0; i < count; ++i) {
            candidate = completion(prefix, command, i);
            int w = ed_cells(candidate, strlen(candidate));
            if (column && column + 2 + w > e->columns - 1) {
                fputs("\r\n", stdout);
                column = 0;
            }
            if (column) { fputs("  ", stdout); column += 2; }
            fputs(candidate, stdout);
            column += w;
        }
        fputs("\r\n", stdout);
        return;
    }

    size_t n = 0;
    for (size_t i = 0; i < common; ++i) {
        if (n + 2 >= sizeof escaped) return;
        char c = match[i];
        if (ed_break(c) || c == '\'' || c == '"' || c == '\\' || c == ';' || c == '&')
            escaped[n++] = '\\';
        escaped[n++] = c;
    }
    if (count == 1 && common && match[common - 1] != '/' && stop == e->len)
        escaped[n++] = ' ';
    ed_replace(e, start, stop, escaped, n);
}

static void ed_recall(struct ed_line *e, int older, int *offset, char *draft)
{
    if (older) {
        if (*offset == ed_count) return;
        if (!*offset) memcpy(draft, e->s, e->len + 1);
        ++*offset;
    } else {
        if (!*offset) return;
        --*offset;
    }
    const char *s = *offset ? ed_history[(ed_serial - (unsigned long)*offset) % ED_HISTORY] : draft;
    size_t n = strlen(s);
    ed_replace(e, 0, e->len, s, n);
}

static int64_t ed_slip_cursor(const struct ed_line *e)
{
    static int64_t ready;
    int64_t now = monotonic_ms();
    if (e->columns < 4 || now < ready) return 0;
    fputs(e->entire && e->pos ? "\033[D" : "\033[C", stdout);
    fflush(stdout);
    ready = now + 1800;
    return now + 100 + draw_lots(31);
}

static int edit_line(char *out, size_t cap)
{
    struct ed_line e = {out, cap < ED_BYTES ? cap : ED_BYTES, 0, 0, 0, 0, 0};
    char draft[ED_BYTES], sequence[24], utf8[4];
    int recalled = 0, esc = 0, paste = 0, after_cr = 0, pending = 0, needed = 0;
    size_t sn = 0;
    out[0] = 0;
    shell_mark('A');
    ed_paint(&e);
    shell_mark('B'); fflush(stdout);
    int64_t drift = monotonic_ms() + 7000 + draw_lots(12000), cursor_home = 0;
    for (;;) {
        unsigned char c;
        int timeout = -1;
        if (esc) timeout = 180;
        else if (cursor_home || (!paste && !pending && experience() >= 2)) {
            int64_t left = (cursor_home ? cursor_home : drift) - monotonic_ms();
            timeout = left > 0 ? (int)left : 0;
        }
        int ev = input_event(&c, timeout);
        if (ev == -2 || ev == -3) {
            int old_cols = e.columns;
            cursor_home = 0;
            ed_paint(&e);
            if (ev == -2 && agitation(3))
                margin_echo(e.len ? e.s : last_ink(), old_cols - 6, 2);
            continue;
        }
        if (cursor_home) {
            /* The editor owns the real cursor. Restore it before handling
               a key, especially Return or the incremental append path. */
            cursor_home = 0;
            ed_paint(&e);
            if (!ev) continue;
        }
        if (ev < 0) return -1;
        if (!ev) {
            if (esc) { esc = 0; sn = 0; continue; }
            cursor_home = ed_slip_cursor(&e);
            if (experience() >= 3 && !draw_lots(3)) publish_directory(1);
            drift = monotonic_ms() + 11000 + draw_lots(16000);
            continue;
        }
        drift = monotonic_ms() + 7000 + draw_lots(12000);
        if (!paste && c == 3) {
            ed_finish_row(&e, "^C");
            return 2;
        }
        int previous_recall = recalled;

        if (esc == 1) {
            esc = 0;
            if (c == '[' || c == 'O') { esc = 2; sn = 0; continue; }
            /* A lone escape leaves the current line intact. */
        } else if (esc == 2) {
            if (sn + 1 < sizeof sequence) sequence[sn++] = (char)c;
            if (c < 0x40 || c > 0x7e) continue;
            sequence[sn] = 0; esc = 0;
            if (!strcmp(sequence, "200~")) { paste = 1; after_cr = 0; continue; }
            if (!strcmp(sequence, "201~")) { paste = 0; ed_paint(&e); continue; }
            if (paste) continue;
            if (!strcmp(sequence, "A") || !strcmp(sequence, "B"))
                ed_recall(&e, sequence[0] == 'A', &recalled, draft);
            else if (!strcmp(sequence, "C")) e.pos = ed_forward(e.s, e.pos, e.len);
            else if (!strcmp(sequence, "D")) e.pos = ed_back(e.s, e.pos);
            else if (!strcmp(sequence, "H") || !strcmp(sequence, "1~")) e.pos = 0;
            else if (!strcmp(sequence, "F") || !strcmp(sequence, "4~")) e.pos = e.len;
            else if (!strcmp(sequence, "3~"))
                ed_replace(&e, e.pos, ed_forward(e.s, e.pos, e.len), "", 0);
            ed_paint(&e);
            if (previous_recall != recalled && experience() && (agitation(1) || !draw_lots(5)))
                cursor_home = ed_slip_cursor(&e);
            continue;
        }
        if (c == 27) { esc = 1; pending = 0; continue; }
        if (paste && (c == '\r' || c == '\n' || c == '\t')) {
            if (c == '\n' && after_cr) { after_cr = 0; continue; }
            after_cr = c == '\r'; c = ' ';
        } else after_cr = 0;
        if (pending && (c & 0xc0) != 0x80) pending = 0;
        if (c >= 32 && c != 127) {
            if (!pending) {
                if (c < 0x80) needed = 1;
                else if (c >= 0xc2 && c <= 0xdf) needed = 2;
                else if (c >= 0xe0 && c <= 0xef) needed = 3;
                else if (c >= 0xf0 && c <= 0xf4) needed = 4;
                else continue;
            }
            utf8[pending++] = (char)c;
            if (pending != needed) continue;
            pending = 0;
            int w;
            if (term_glyph(utf8, (size_t)needed, &w) != needed) continue;
            int appended = e.pos == e.len;
            if (!ed_replace(&e, e.pos, e.pos, utf8, (size_t)needed)) continue;
            if (paste) continue;
            if (appended && e.entire && e.end_column + w < e.columns - 1) {
                fwrite(utf8, 1, (size_t)needed, stdout);
                e.end_column += w;
                fflush(stdout);
                continue;
            }
        } else if (paste) continue;
        else if (c == '\r' || c == '\n') {
            ed_finish_row(&e, "");
            if (e.len) {
                memcpy(ed_history[ed_serial++ % ED_HISTORY], out, e.len + 1);
                if (ed_count < ED_HISTORY) ++ed_count;
            }
            return 1;
        } else if (c == 4 && !e.len) {
            fputs("\r\n", stdout); fflush(stdout); return 0;
        } else if (c == 4) ed_replace(&e, e.pos, ed_forward(e.s, e.pos, e.len), "", 0);
        else if (c == 127 || c == 8) {
            if (!e.pos && agitation(1)) margin_echo(last_ink(), e.end_column + 3, experience());
            ed_replace(&e, ed_back(e.s, e.pos), e.pos, "", 0);
        }
        else if (c == 1) e.pos = 0;
        else if (c == 5) e.pos = e.len;
        else if (c == 2) e.pos = ed_back(e.s, e.pos);
        else if (c == 6) e.pos = ed_forward(e.s, e.pos, e.len);
        else if (c == 21) ed_replace(&e, 0, e.pos, "", 0);
        else if (c == 11) ed_replace(&e, e.pos, e.len, "", 0);
        else if (c == 23) {
            size_t p = e.pos;
            while (p && e.s[p - 1] == ' ') --p;
            while (p && e.s[p - 1] != ' ') p = ed_back(e.s, p);
            ed_replace(&e, p, e.pos, "", 0);
        } else if (c == '\t') ed_tab(&e);
        else if (c == 16 || c == 14) ed_recall(&e, c == 16, &recalled, draft);
        else if (c == 12) clear_display();
        else if (c == 26) { raise(SIGTSTP); continue; }
        else continue;
        ed_paint(&e);
        if (previous_recall != recalled && experience() && (agitation(1) || !draw_lots(5)))
            cursor_home = ed_slip_cursor(&e);
    }
}
/*
 * A scan of the session buffer. The original scan lines stay latched while
 * the log feeds back into the reader. Each color plane reads the same bytes
 * at a different column offset. The lower tear exposes those bytes as dots.
 */
enum { SC_LINES = 48, SC_LIVE = 4, SC_BYTES = 512, SC_CELLS = SC_BYTES };
enum sc_ink {
    SC_DEFAULT, SC_DIM, SC_PAPER, SC_RED, SC_GREEN, SC_BLUE, SC_MAGENTA,
    SC_CYAN, SC_DARK, SC_HOT, SC_INVERSE, SC_VIOLET, SC_COLD
};
typedef struct { uint32_t cp; unsigned char width; uint16_t byte; } ScGlyph;
typedef struct { ScGlyph cell[SC_CELLS]; int length; } ScStrip;
typedef struct {
    unsigned char bytes[SC_BYTES];
    int length;
    ScStrip plain, misread;
} ScLine;

static ScLine sc_memory[SC_LINES], sc_live[SC_LIVE];
static int sc_live_count, sc_old_load = -1;
static int sc_count, sc_follow_line, sc_write_line, sc_search_line, sc_utf_line;
static unsigned sc_seed;

/* Decode one glyph whose UTF-8 representation term_glyph already validated. */
static uint32_t sc_decode(const unsigned char *p, int n)
{
    if (n == 1) return *p;
    uint32_t cp = *p & (n == 2 ? 31u : n == 3 ? 15u : 7u);
    for (int i = 1; i < n; ++i) cp = (cp << 6) | (p[i] & 63u);
    return cp;
}

static void sc_put_rune(uint32_t cp)
{
    if (cp < 128) putchar((int)cp);
    else {
        unsigned char bytes[4];
        int n = cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        for (int i = n - 1; i > 0; --i) {
            bytes[i] = (unsigned char)(0x80 | (cp & 63));
            cp >>= 6;
        }
        bytes[0] = (unsigned char)((n == 2 ? 0xc0 : n == 3 ? 0xe0 : 0xf0) | cp);
        fwrite(bytes, 1, (size_t)n, stdout);
    }
}

/* These are deliberately small repertoires. A width check tells us how far
   the cursor advances, not whether the selected terminal font has a glyph. */
static uint32_t sc_mark[8], sc_quads[16], sc_tracks[8], sc_sextants[64];
static uint32_t sc_bits[256], sc_octet[256];
static void sc_prepare_type(void)
{
    static int prepared = -1;
    if (prepared == glyph_tier) return;
    prepared = glyph_tier;
    static const uint16_t marks[] = {0x0307,0x0332,0x0305,0x0336,0x0323,0x030d,0x0338,0x033f};
    static const uint16_t quads[] = {
        ' ',0x2598,0x259d,0x2580,0x2596,0x258c,0x259e,0x259b,
        0x2597,0x259a,0x2590,0x259c,0x2584,0x2599,0x259f,0x2588
    };
    static const char fallback[] = " .'^.,:/.:|T_L#@";
    static const uint16_t tracks[] = {0x258f,0x258e,0x258d,0x258c,0x2591,0x2592,0x2593,0x2588};
    for (int i = 0; i < 8; ++i) {
        uint32_t mark = marks[glyph_tier >= 2 ? i : i % 4];
        sc_mark[i] = glyph_tier && glyph_fits(mark, 0) ? mark : 0;
        sc_tracks[i] = glyph_tier && glyph_fits(tracks[i], 1) ? tracks[i] : (uint32_t)"|!|I:+#H"[i];
    }
    for (int i = 0; i < 16; ++i)
        sc_quads[i] = glyph_tier && glyph_fits(quads[i], 1) ? quads[i] : (uint32_t)fallback[i];
    /* Sextants are numbered across three rows of two. Unicode skips the
       blank, the two full-height half blocks (21, 42), and the solid block. */
    for (int mask = 0; mask < 64; ++mask) {
        int quad = (mask & 3) | (mask & 12) | ((mask >> 2) & 12);
        sc_sextants[mask] = sc_quads[quad];
        if (glyph_tier >= 2 && mask && mask != 21 && mask != 42 && mask != 63) {
            uint32_t cp = 0x1fb00u + (unsigned)(mask - 1 - (mask > 21) - (mask > 42));
            if (glyph_fits(cp, 1)) sc_sextants[mask] = cp;
        }
    }
    for (unsigned b = 0; b < 256; ++b) {
        uint32_t cp = byte_scalar((unsigned char)b);
        sc_octet[b] = cp < 128 || (glyph_tier && glyph_fits(cp, 1)) ? cp : '?';
        sc_bits[b] = glyph_tier && glyph_fits(0x2800u + b, 1) ? 0x2800u + b :
                     sc_quads[(b ^ (b >> 4)) & 15u];
    }
}

static void sc_add(ScStrip *s, uint32_t cp, int width, int byte)
{
    if (width <= 0 || s->length + width > SC_CELLS) return;
    s->cell[s->length++] = (ScGlyph){ cp, (unsigned char)width, (uint16_t)byte };
    if (width == 2) s->cell[s->length++] = (ScGlyph){ 0, 0, 0 };
}

/* Both the retained and newly written scan lines pass through the same decoders. */
static void sc_load(ScLine *line, const char *s)
{
    size_t length = strlen(s);
    line->plain.length = line->misread.length = line->length = 0;
    for (size_t pos = 0; pos < length && line->length < SC_BYTES;) {
        int w = 0;
        int n = term_glyph(s + pos, length - pos, &w);
        if (n < 1) { ++pos; continue; }
        if (n > SC_BYTES - line->length) break;
        const unsigned char *g = (const unsigned char *)s + pos;
        pos += (size_t)n;
        if (*g < 32 || *g == 127 || !w) continue;
        uint32_t scalar = sc_decode(g, n);
        if (scalar < 0xa0 && scalar >= 0x80) continue;
        sc_add(&line->plain, scalar, w, line->length);
        for (int j = 0; j < n; ++j) {
            unsigned char b = g[j];
            sc_add(&line->misread, sc_octet[b], 1, line->length);
            line->bytes[line->length++] = b;
        }
    }
}

static void sc_latch(const char *const *lines, int count)
{
    int start = count > SC_LINES ? count - SC_LINES : 0;
    sc_count = 0;
    sc_seed = 2166136261u;
    sc_search_line = sc_write_line = sc_follow_line = sc_utf_line = -1;
    for (int i = start; i < count; ++i) {
        const char *s = lines[i];
        ScLine *line = &sc_memory[sc_count];
        sc_load(line, s);
        if (!line->length) continue;
        int high = 0;
        for (int j = 0; j < line->length; ++j) {
            unsigned char b = line->bytes[j];
            sc_seed = (sc_seed ^ b) * 16777619u;
            high |= b >= 128;
        }
        if (strstr(s, "tail ") && strstr(s, "-f")) sc_follow_line = sc_count;
        if (strstr(s, "echo ") && strstr(s, ">>")) sc_write_line = sc_count;
        if (strstr(s, "grep ")) sc_search_line = sc_count;
        if (high && (sc_utf_line < 0 || strstr(s, "caf"))) sc_utf_line = sc_count;
        ++sc_count;
    }
    if (!sc_count) return;
    if (sc_follow_line < 0) sc_follow_line = sc_count - 1;
    if (sc_search_line < 0) sc_search_line = sc_follow_line;
    if (sc_write_line < 0) sc_write_line = sc_search_line;
    if (sc_utf_line < 0) sc_utf_line = sc_write_line;
}

static void sc_set_ink(int id, int color)
{
    /* The original rows inherit the terminal profile. Failed bands have
       their own black level, so a light profile fractures just as clearly. */
    static const char *const sgr[] = {
        "0", "0;2", "0;38;5;252;48;5;233", "0;38;5;203;48;5;233",
        "0;38;5;114;48;5;233", "0;38;5;111;48;5;233", "0;38;5;170;48;5;233",
        "0;38;5;116;48;5;233", "0;38;5;239;48;5;233", "0;38;5;224;48;5;89",
        "0;38;5;233;48;5;152", "0;38;5;61;48;5;234", "0;38;5;67;48;5;17"
    };
    static const char *const mono[] = {
        "0","0;2","0","0;1","0","0;2","0;4","0;1","0;2","0;7","0;1;7","0;2","0;4"
    };
    printf("\033[%sm", color ? sgr[id] : mono[id]);
}

static ScGlyph sc_read(const ScStrip *strip, int x, int tile, int gap)
{
    if (tile && x >= 0) x %= strip->length + gap;
    if (x >= 0 && x < strip->length && strip->cell[x].width)
        return strip->cell[x];
    return (ScGlyph){ ' ', 1, 0 };
}

static int sc_wrap(int value, int mod)
{
    int n = value % mod;
    return n >= 0 ? n : n + mod;
}

static void sc_invalidate(void)
{
    sc_old_load = -1;
}

static void scanout(const char *const *lines, int count, unsigned long generation,
                    size_t feedback_bytes, int rows, int cols, int color)
{
    /* A new reader starts at generation zero. This also wipes any old burn-in. */
    static unsigned long previous_generation;
    static int old_rows, old_cols, old_color;
    static int field;
    static int64_t next_field;
    sc_prepare_type();
    int new_batch = generation != previous_generation;
    if (generation == 0 || generation < previous_generation || !sc_count) {
        sc_latch(lines, count);
        sc_live_count = 0;
        field = 0;
        next_field = 0;
        sc_invalidate();
    }
    if (new_batch && generation) {
        sc_live_count = 0;
        for (int i = count - 1; i >= 0 && sc_live_count < SC_LIVE; --i) {
            ScLine *next = &sc_live[sc_live_count];
            sc_load(next, lines[i]);
            if (next->length) ++sc_live_count;
        }
    }
    previous_generation = generation;
    int g = generation < 14 ? (int)generation : 14;
    int byte_load = feedback_bytes < 1536 ? (int)(feedback_bytes / 256) : 6;
    int load = (3 * g + byte_load) / 4;
    if (load > 10) load = 10;
    if (!sc_count || rows < 2 || cols < 2) return;
    int64_t now = monotonic_ms();
    int move_field = load >= 5 && now >= next_field;
    if (!move_field && !new_batch && load == sc_old_load &&
        rows == old_rows && cols == old_cols && color == old_color) return;
    if (move_field) {
        field = (field + 1) % 12;
        next_field = now + 140;
    }
    sc_old_load = load;
    old_rows = rows;
    old_cols = cols;
    old_color = color;

    int height = rows, width = cols - 1;
    int tear = height * (30 + (int)(sc_seed % 12)) / 100;
    int register_x = width * (54 + (int)(sc_seed % 10)) / 100;
    int front = height - (height * load + 7) / 10;
    int drift = field < 6 ? field : 11 - field;
    unsigned pass = sc_seed ^ ((uint32_t)generation * 0x85ebca6bu);
    const ScLine *lock = &sc_memory[sc_write_line];
    int sync_bits = lock->bytes[generation % (unsigned)lock->length];
    int tracking_top = height * (30 + (sync_bits & 15)) / 100;
    int tracking_end = tracking_top + 2 + height * (load - 5) / 18;
    int last_ink = -1;
    for (int y = 0; y < height; ++y) {
        printf("\033[%d;1H", y + 1);
        int original = sc_count - height + y;
        int failed = load && y >= front;
        /* The first few rows retain the prompt cadence even at full exposure. */
        int native = !failed || (load >= 7 && y < height / 8);
        int band = y - tear, rel = band < 0 ? -band : band;
        int index = sc_wrap(original, sc_count), offset = 0, tile = 0;
        int tint = SC_DEFAULT;
        if (!native) {
            tint = load >= 4 ? SC_PAPER : SC_DIM;
            if (load <= 2) {
                /* A single stale line appears one cell out of register. */
                if (y + 1 == height) { index = sc_follow_line; offset = -load; }
            } else if (load >= 5 && rel <= 1 + height * (load - 4) / 18) {
                /* A whole scan group is read three times with unequal phase. */
                int phase = sc_wrap(band, 3);
                int triplet = (y + 2 - tear + height * 3) / 3;
                int source[] = { sc_search_line, sc_write_line, sc_follow_line };
                index = source[triplet % 3];
                offset = phase == 0 ? 2 : phase == 1 ? 0 : -3;
                offset += (triplet % 3 == 2 ? width / 5 : 0) - 4;
                tint = phase == 0 ? SC_RED : phase == 1 ? SC_GREEN : SC_BLUE;
                tile = 1;
            } else if (load >= 4 && y >= height * 2 / 3) {
                index = y % 5 == 0 ? sc_utf_line :
                        y % 5 == 1 ? sc_write_line : sc_wrap(original / 2, sc_count);
                offset = (y / 3 % 4) * 3;
                tile = load >= 6;
                tint = y % 4 == 2 ? SC_CYAN : y % 4 == 3 ? SC_MAGENTA : SC_PAPER;
            } else {
                if (y % 4 == 1) { index = sc_follow_line; offset = -2; tint = SC_RED; }
                if (y % 4 == 2) { index = sc_follow_line; offset = 1; tint = SC_CYAN; }
            }
        }
        const ScLine *line = &sc_memory[index];
        int age = height - 1 - y;
        int fresh = age < sc_live_count;
        /* A locked horizontal line still carries the intact search or write
           command beside its displaced copies. */
        int witness = !fresh && load >= 5 && (y == height / 3 ||
                      (height >= 20 && y == height * 2 / 3));
        if (fresh) {
            /* The feed drains from oldest to newest at the bottom, including
               on batches too small to advance the damage boundary. Keep
               the leading bytes readable when the right-hand bank splits. */
            line = &sc_live[age];
            offset = 0;
        } else if (witness) {
            line = &sc_memory[y == height / 3 ? sc_search_line : sc_write_line];
            native = 1;
            tint = SC_DEFAULT;
        } else if (sc_live_count && !native && load >= 5 && rel <= 2) {
            /* The displaced center scan group picks up this batch's last
               line instead of another copy of the latched prompt. */
            line = &sc_live[0];
        }
        int seam = register_x + ((band / 3) % 4) * 2;
        unsigned clock_byte = line->bytes[((unsigned)y / 3 + generation) % (unsigned)line->length];
        int packet = width * (15 + (clock_byte & 31)) / 100;
        int packet_end = packet + 3 + width * (load + 2) / 40;
        int slip_at = packet + (int)((clock_byte + (unsigned)drift) % (unsigned)(packet_end - packet));
        int slip_armed = glyph_tier && load >= 7 && (y + sync_bits) % 4 == 0;
        int tracking = load >= 7 && y >= tracking_top && y < tracking_end;
        for (int x = 0; x < width;) {
            ScGlyph glyph = { ' ', 1, 0 };
            int ink = tint;
            uint32_t over = 0, under = 0;
            if (native || (fresh && x < width / 3 && x < (load >= 4 ? 24 : 4))) {
                if (fresh || witness || original >= 0) glyph = sc_read(&line->plain, x, 0, 1);
                ink = SC_DEFAULT;
            } else {
                int sample = x + offset;
                const ScLine *owner = line;
                const ScStrip *strip = &line->plain;
                int shifted = load >= 5 && x >= packet && x < packet_end;
                if (shifted) {
                    int delta = 1 + (int)(clock_byte >> 6) + drift / 2;
                    sample += (y / 3) % 2 ? delta : -delta;
                }
                int right_register = load >= 4 && x >= seam;
                if (right_register) {
                    sample += (y % 3 == 0 ? 4 : -1) + load / 3;
                    ink = y % 3 == 0 ? SC_MAGENTA : y % 3 == 1 ? SC_CYAN : SC_PAPER;
                }
                /* The decoder loses its UTF-8 state in a contiguous bank. */
                if (load >= 5 && x > seam - width / 5 && y > height / 2 &&
                    ((y + 2) / 3) % 3 != 0) {
                    owner = line->misread.length != line->plain.length ?
                            line : &sc_memory[sc_utf_line];
                    strip = &owner->misread;
                    ink = right_register ? SC_COLD : SC_MAGENTA;
                }
                glyph = sc_read(strip, sample, tile, 3 + (index % 5));
                /* Leakage at the edge of a blank cell exposes an adjacent plane. */
                if (load >= 6 && tile && glyph.cp == ' ' && x < seam) {
                    ScGlyph fringe = sc_read(strip, sample + 2, tile, 3 + (index % 5));
                    if (fringe.width == 1 && fringe.cp != ' ') { glyph = fringe; ink = SC_VIOLET; }
                }
                /* The same command byte drives several stacked rows while the
                   field walks a few columns. Only this bank loses vertical sync. */
                int track_x = x - register_x - drift + 2;
                if (tracking && track_x >= 0 && track_x < 3 + width * (load - 6) / 25) {
                    int addr = sc_wrap(sync_bits + track_x / 2 +
                                       (y - tracking_top) / 8, lock->length);
                    unsigned bits = lock->bytes[addr];
                    glyph = (ScGlyph){ sc_tracks[(bits >> (track_x % 5)) & 7], 1, 0 };
                    ink = (track_x % 6 == 0) ? SC_COLD : SC_VIOLET;
                } else if (load >= 8 && y >= height * 2 / 3 && x > seam &&
                           (x < seam + (load - 7) * width / 12 || y + 2 >= height)) {
                    const ScLine *bus = sc_live_count ? &sc_live[y % sc_live_count] : &sc_memory[sc_follow_line];
                    int addr = sc_wrap(x - seam + (y / 2) * 7, bus->length);
                    unsigned bits = bus->bytes[addr];
                    int plane = (x - seam) / 5 % 3;
                    uint32_t fragment = plane == 0 ? sc_bits[bits] :
                        plane == 1 ? sc_sextants[(bits >> (2 * (y & 1))) & 63u] :
                                     sc_quads[(bits >> (4 * (y & 1))) & 15u];
                    glyph = (ScGlyph){ fragment, 1, 0 };
                    ink = (y % 6 == 2) ? SC_INVERSE : (y % 6 == 3) ? SC_CYAN : SC_DARK;
                } else if (glyph_tier && ((glyph.cp > ' ' && glyph.cp < 127) ||
                           (glyph.cp >= 0xc0 && glyph.cp <= 0x2af) ||
                           (glyph.cp >= 0x3400 && glyph.cp <= 0x9fff))) {
                    /* The final continuation byte samples a neighbouring byte
                       out of phase. Only the displayed copy of one Han glyph
                       on this scan line can pick up the six displaced bits. */
                    if (slip_armed && shifted && x >= slip_at && x >= width / 3 &&
                        glyph.width == 2 && glyph.cp >= 0x4e00 && glyph.cp <= 0x9fff) {
                        slip_armed = 0;
                        int addr = (glyph.byte + 3 + drift % 3) % owner->length;
                        uint32_t displaced = glyph.cp ^ (owner->bytes[addr] & 63u);
                        if (displaced != glyph.cp && glyph_fits(displaced, 2)) glyph.cp = displaced;
                    }
                    unsigned signal = coarse_noise(glyph.byte, y / 2,
                                      pass ^ glyph.cp ^ owner->bytes[glyph.byte]);
                    int strength = load + (shifted ? 9 : 0);
                    if (signal % 56u < (unsigned)strength) {
                        over = sc_mark[(signal >> 8) & 7];
                        if (shifted && load >= 8 && (signal & 3) == 0 &&
                            over && over != sc_mark[1]) under = sc_mark[1];
                    }
                }
            }
            if (glyph.width > width - x) { glyph = (ScGlyph){ ' ', 1, 0 }; over = under = 0; }
            if (ink != last_ink) { sc_set_ink(ink, color); last_ink = ink; }
            sc_put_rune(glyph.cp);
            x += glyph.width;
            if (over) {
                sc_put_rune(over);
                if (under) sc_put_rune(under);
                printf("\033[%dG", x + 1);
            }
        }
        /* Avoid automatic wrap at the last column of the real terminal. */
        fputs("\033[0m\033[K", stdout);
        last_ink = SC_DEFAULT;
    }
    fputs("\033[0m", stdout);
}
static int recent(const char **rows, int limit)
{
    int n = next_row < (unsigned long)limit ? (int)next_row : limit;
    for (int i = 0; i < n; ++i)
        rows[i] = recording[(next_row - (unsigned long)n + (unsigned long)i) % SESSION_ROWS];
    return n;
}

static void reader_edge(int h, int w, int rows, int thumb)
{
    for (int y=h-rows; y<h; ++y) {
        printf("\033[%d;%dH",y+1,w-1);
        fputs(y==thumb ? "\033[7m " : "\033[2m│",stdout);
        fputs("\033[0m",stdout);
    }
}

/* The guide and the prompt have scrolled away before the alternate screen
   takes over. Its first frame uses the same transcript that filled the glass. */
static void frame(unsigned long passes, size_t bytes)
{
    const char *rows[SC_LINES];
    int count = recent(rows, SC_LINES);
    struct winsize w = dimensions();
    scanout(rows, count, passes, bytes, w.ws_row, w.ws_col, color);
    if (passes >= 6 && w.ws_row>=6 && w.ws_col>=16) {
        int reach = passes >= 12 ? w.ws_row : (int)(passes-5)*w.ws_row/7;
        reader_edge(w.ws_row,w.ws_col,reach,w.ws_row-1);
    }
    fflush(stdout);
}

static void follow_log(void)
{
    unsigned long cursor = command_end;
    unsigned long visible_rows = next_row-command_end;
    int field = -1;
    feedback_pass = 0;
    size_t bytes = 0;
    int64_t next_read = monotonic_ms() + 1400;
    while (!stopping && !done) {
        int waiting = cursor == next_row;
        int64_t left = next_read - monotonic_ms();
        unsigned char key;
        int ev = input_event(&key, waiting ? -1 : (left > 0 ? (int)left : 0));
        if (ev == -1) { done = 1; break; }
        if (ev == 1) {
            if (key == 3) break;
            if (key == 26) raise(SIGTSTP);
            continue;
        }
        if (ev == -2 || ev == -3) {
            if (alt_screen) {
                sc_invalidate();
                frame((unsigned long)field, bytes);
            }
            continue;
        }

        /* Consume exactly the records appended since the previous read.
           Printing a record appends it again. With tail -n 0 there is
           nothing to feed back, so the display simply waits for Ctrl-C. */
        unsigned long end = next_row;
        if (cursor >= end) continue;
        ++feedback_pass;
        if (field < 0) visible_rows += end-cursor;
        for (; cursor < end; ++cursor) {
            char line[SESSION_LINE];
            snprintf(line, sizeof line, "%s", recording[cursor % SESSION_ROWS]);
            play_log_line(line, !alt_screen);
            bytes += strlen(recording[(next_row - 1) % SESSION_ROWS]) + 1;
        }
        if (field < 0) {
            unsigned long rows = dimensions().ws_row;
            if (rows > SC_LINES) rows = SC_LINES;
            if (feedback_pass >= 3 && visible_rows >= rows) {
                switch_screen(1);
                field = 0;
                bytes = 0;
            }
        } else ++field;
        if (field == 8 && experience() >= 3) slip_window();
        if (field >= 0) frame((unsigned long)field, bytes);
        if (field == 6 || field == 12) {
            struct winsize sz = dimensions();
            retransmit(last_ink(), sz.ws_row - 1, sz.ws_col / 2, field == 6 ? 3 : 6);
        }
        fflush(stdout);
        if (field == 12) {
            final_reader("tail -f",(unsigned)field,bytes);
            break;
        }
        next_read = monotonic_ms() + (feedback_pass < 3 ? 1150 : field < 3 ? 850 : 620);
    }
    if (feedback_pass >= 5) {
        const char *last = recording[(next_row - 1) % SESSION_ROWS];
        snprintf(phosphor, sizeof phosphor, "%s", end_fragment(last, 5));
    }
    if (!stopping && !done) {
        switch_screen(0);
        emit("^C");
        interrupt_echo("tail");
    }
    fflush(stdout);
    following = 0;
}

/* A pager for the in-memory files and the manual. A row is a slice of the
   original UTF-8 text: resize and search can recover the same reading position. */
struct pg_row { const char *s; size_t n; int topic, number; };
struct pg_view {
    const char *path, *file;
    int chapter, selected, top, count, cols, rows, hit;
    size_t capacity;
    struct pg_row *line;
    char query[96], saved_query[96];
    int editing, not_found;
    char remnant[256];
    int remnant_y, remnant_size, old_edge, gentle;
    int64_t decay, next_turn_trace;
};

static void pager_tracking(int on)
{
    if (on) {
        fputs("\033[?1002h\033[?1006h", stdout);
        if (experience() >= 3) fputs("\033[?1003h", stdout);
    } else {
        fputs("\033[?1003l\033[?1002l\033[?1006l", stdout);
    }
    fflush(stdout);
}

static int pg_index(const struct pg_view *p) { return !p->file && p->chapter < 0; }
static int pg_height(const struct pg_view *p) { return p->rows > 2 ? p->rows - 2 : 1; }

static int pg_clamp(int x, int maximum)
{
    if (x < 0 || maximum < 0) return 0;
    return x > maximum ? maximum : x;
}

static size_t pg_piece(const char *s, size_t n, int cells, int paint)
{
    size_t i = 0;
    while (i < n) {
        int w;
        int k = term_glyph(s + i, n - i, &w);
        if (w > cells) break;
        if (k < 1) {
            if (paint) putchar('?');
            ++i;
        } else {
            if (paint) fwrite(s + i, 1, (size_t)k, stdout);
            i += (size_t)k;
        }
        cells -= w;
    }
    return i;
}

static void pg_wrap(struct pg_view *p, const char *s, int topic, int width)
{
    int number = 1;
    do {
        size_t remain = strcspn(s, "\n");
        do {
            size_t n = pg_piece(s, remain, width, 0);
            /* width is at least two cells, enough for a full-width character. */
            p->line[p->count++] = (struct pg_row){s, n, topic, number};
            s += n;
            remain -= n;
        } while (remain);
        if (!*s) break;
        ++number; ++s;
    } while (*s);
}

static int pg_layout(struct pg_view *p)
{
    const char *body = p->file;
    int index = pg_index(p);
    size_t cap = 0;
    if (index) {
        for (int i = 0; i < lesson_count(); ++i) cap += strlen(topic_name(i)) + 1;
    } else {
        if (!body) body = topic_page(p->chapter);
        cap = strlen(body) + 1;
    }
    if (cap > p->capacity) {
        struct pg_row *rows = realloc(p->line, cap * sizeof *rows);
        if (!rows) return 0;
        p->line = rows;
        p->capacity = cap;
    }
    int numbered = !index && (p->file ? style_less_numbers : style_man_numbers) && p->cols >= 12;
    int w = p->cols - (index ? 5 : numbered ? 8 : 1);
    if (!p->file && style_manwidth && style_manwidth < w) w = style_manwidth;
    if (w < 2) w = 2;
    p->count = 0;
    if (index) {
        for (int i = 0; i < lesson_count(); ++i) pg_wrap(p, topic_name(i), i, w);
    } else pg_wrap(p, body, p->chapter, w);
    return 1;
}

static void pg_reveal(struct pg_view *p, int row)
{
    if (row < p->top) p->top = row;
    if (row >= p->top + pg_height(p)) p->top = row - pg_height(p) + 1;
}

static void pg_select(struct pg_view *p, int topic)
{
    p->selected = pg_clamp(topic, lesson_count() - 1);
    for (int i = 0; i < p->count; ++i)
        if (p->line[i].topic == p->selected) { pg_reveal(p, i); break; }
}

static void pg_change(struct pg_view *p, int chapter)
{
    p->chapter = chapter;
    p->top = 0;
    p->hit = -1;
    p->not_found = 0;
    p->cols = 0;  /* replace all slices before the next paint */
}

static void pg_store_remnant(struct pg_view *p, const char *s, size_t n)
{
    if (n >= sizeof p->remnant) {
        n = sizeof p->remnant - 1;
        while (n && ((unsigned char)s[n] & 0xc0) == 0x80) --n;
    }
    memcpy(p->remnant, s, n);
    p->remnant[n] = 0;
}

/* Hold the row that was actually under the pointer or crossing the viewport.
   Nothing is drawn between events until the held phosphor decays. */
static void pg_retain(struct pg_view *p, int row, int broken)
{
    int depth = experience();
    if (depth < 2 || !p->count) return;
    row = pg_clamp(row, p->count - 1);
    while (!p->line[row].n && row > 0) --row;
    const struct pg_row *r = &p->line[row];
    pg_store_remnant(p, r->s, pg_piece(r->s, r->n, 32, 0));
    p->remnant_y = pg_clamp(row - p->top, pg_height(p) - 1);
    p->old_edge = 0;
    p->gentle = 0;
    p->remnant_size = broken ? 3 : depth >= 3 ? 2 : 1;
    if (broken) retransmit(p->remnant, p->remnant_y + 1, p->cols - 12, 3);
    p->decay = monotonic_ms() + 530 + 280 * p->remnant_size;
}

static void pg_turn_trace(struct pg_view *p, int next, int edge, int broken)
{
    const char *suffix = p->file ? strrchr(p->path, '.') : NULL;
    if (!suffix || strcmp(suffix, ".txt") || (experience() >= 2 && (p->next_turn_trace || broken))) {
        pg_retain(p, edge, broken);
        return;
    }
    if (next == p->top) return;
    int64_t now = monotonic_ms();
    p->decay = 0;
    if (now < p->next_turn_trace) return;
    int step = next > p->top ? 1 : -1;
    int leaves = abs(next - p->top);
    if (leaves > pg_height(p)) leaves = pg_height(p);
    for (int i = 0; i < leaves; ++i) {
        int row = edge + i * step;
        const struct pg_row *r = &p->line[row];
        size_t end = r->n;
        while (end && r->s[end - 1] == ' ') --end;
        int cells = ed_cells(r->s, end);
        if (!cells) continue;
        /* Seven cells of the departing line stay at their original coordinates,
           including the gutter when less is numbering the document. */
        size_t off = pg_piece(r->s, end, cells > 7 ? cells - 7 : 0, 0);
        pg_store_remnant(p, r->s + off, end - off);
        p->old_edge = 1 + ed_cells(r->s, off) + (style_less_numbers && p->cols >= 12 ? 7 : 0);
        p->remnant_y = row - p->top;
        p->remnant_size = 1;
        p->gentle = 1;
        p->decay = now + 410;
        p->next_turn_trace = now + 1250;
        return;
    }
}

static void pg_resize_trace(struct pg_view *p, int new_columns, int stressed)
{
    if (new_columns == p->cols || experience() < 2 || !p->count) return;
    /* Preserve the last glyphs of the longest visible OLD slice before reflow.
       On expansion the stain stays where the former right margin stood. */
    int row = p->top, longest = 0;
    for (int i = p->top; i < p->count && i < p->top + pg_height(p); ++i) {
        const struct pg_row *r = &p->line[i];
        int cells = ed_cells(r->s, r->n);
        if (cells > longest) { row = i; longest = cells; }
    }
    const struct pg_row *r = &p->line[row];
    size_t off = r->n;
    for (int i = 0; i < 5 && off > 0; ++i) off = ed_back(r->s, off);
    pg_retain(p, row, stressed);
    pg_store_remnant(p, r->s + off, r->n - off);
    p->old_edge = new_columns > p->cols ? p->cols - 2 : new_columns - 7;
}

static void pg_draw_row(const struct pg_view *p, int y, int w)
{
    int i = p->top + y;
    printf("\033[%d;1H\033[0m\033[2K", y + 2);
    if (i >= p->count) return;
    const struct pg_row *r = &p->line[i];
    int indent = 0;
    if (pg_index(p) && w >= 6) {
        if (r->topic == p->selected) fputs("\033[7m", stdout);
        if (i && p->line[i - 1].topic == r->topic) fputs("    ", stdout);
        else printf("%2d  ", r->topic + 1);
        indent = 4;
    }
    if (!pg_index(p) && w >= 11 && (p->file ? style_less_numbers : style_man_numbers)) {
        if (i && p->line[i-1].number == r->number) fputs("       ",stdout);
        else printf("%6d ",r->number);
        indent=7;
    }
    if (i == p->hit) fputs("\033[4m", stdout);
    pg_piece(r->s, r->n, w - indent, 1);
}

static void pg_draw(const struct pg_view *p)
{
    int w = p->cols > 1 ? p->cols - 1 : 1;
    char label[512];
    const int index = pg_index(p);
    if (p->rows >= 3) {
        if (p->file) snprintf(label, sizeof label, "%s", p->path);
        else if (index) snprintf(label, sizeof label, "%s", ui_english ? "newbie-shell Manual    Contents" : "UNIX 入门手册    目录");
        else {
            const char *name = topic_name(p->chapter);
            const char *part = strstr(name," · ");
            const char *entry = part ? part + strlen(" · ") : name;
            snprintf(label,sizeof label,ui_english ? "%s(1)    newbie-shell User Commands    %s(1)" : "%s(1)    newbie-shell 用户手册    %s(1)",entry,entry);
        }
        fputs("\033[H\033[0m\033[2K\033[1m", stdout);
        pg_piece(label, strlen(label), w, 1);
        for (int y = 0; y < pg_height(p); ++y) pg_draw_row(p, y, w);
        if (p->decay && p->remnant[0] && (w >= 16 || (p->gentle && w >= 2))) {
            /* The three registers lose alignment at the old text's right edge. */
            int layers = p->remnant_size;
            for (int k = 0; k < layers; ++k) {
                int x = p->old_edge > 0 ? p->old_edge + k : w - (layers * 3 + 2) + k * 2;
                x = pg_clamp(x, p->gentle ? w : w - 1);
                if (x < 1) x = 1;
                int y = 2 + pg_clamp(p->remnant_y + k, pg_height(p) - 1);
                printf("\033[%d;%dH", y, x);
                const char *ink = "\033[0;2m";
                if (p->gentle && color) ink = "\033[0;38;5;138m";
                else if (color && layers > 1)
                    ink = k == 0 ? "\033[0;38;5;131;48;5;52m" :
                          k == 1 ? "\033[0;38;5;80;48;5;23m" : "\033[0;38;5;111;48;5;17m";
                else if (k == 1) ink = "\033[0;7m";
                fputs(ink, stdout);
                size_t shown = pg_piece(p->remnant, strlen(p->remnant), w - x + 1, 1);
                if (k) overprint(p->remnant,shown,(unsigned)k);
            }
        }
    }
    printf("\033[%d;1H\033[0m\033[2K", p->rows);
    if (p->editing) {
        snprintf(label, sizeof label, "/%s", p->query);
    } else if (p->not_found) {
        snprintf(label, sizeof label, ui_english ? "Pattern not found: %s    / search" : "未找到 %s    / 重新搜索", p->query);
    } else if (index) {
        snprintf(label, sizeof label, "%s", ui_english ? "↑↓ choose  Enter open  / search  q back" : "↑↓ 选章  回车打开  / 搜索  q 返回");
    } else {
        int end = p->top + pg_height(p);
        if (end > p->count) end = p->count;
        if (!p->file && style_more)
            snprintf(label,sizeof label,ui_english ? "--More--(%d%%)    Space next  q back" : "--More--(%d%%)    空格翻页  q 返回",p->count ? 100*end/p->count : 100);
        else snprintf(label,sizeof label,ui_english ? "%s    %d/%d  / search  %sq back" : "%s    %d/%d  / 搜索  %sq 返回",
                      end==p->count ? "(END)" : ":",end,p->count,p->file ? "" : ui_english ? "← index  " : "← 目录  ");
    }
    if (!p->editing) fputs("\033[7m", stdout);
    pg_piece(label, strlen(label), w, 1);
    fputs(p->editing ? "\033[0m\033[?25h" : "\033[0m\033[?25l", stdout);
    fflush(stdout);
}

enum { PG_UP = 256, PG_DOWN, PG_LEFT, PG_RIGHT, PG_PGUP, PG_PGDN, PG_HOME, PG_END,
       PG_MOUSE, PG_PASTE_ON, PG_PASTE_OFF, PG_DELETE, PG_UNKNOWN, PG_RESIZED, PG_CLOSED, PG_FOCUS_IN, PG_FOCUS_OUT };
struct pg_mouse { int button, x, y, release; };

static int pg_subkey(unsigned char *c)
{
    int r = input_event(c, 120);
    if (r == 1) return 1;
    if (r == -2 || r == -3) return PG_RESIZED;
    return r < 0 ? PG_CLOSED : PG_UNKNOWN;
}

static int pg_escape(struct pg_mouse *m)
{
    unsigned char c;
    int r = pg_subkey(&c);
    if (r != 1) return r == PG_UNKNOWN ? 27 : r;
    if (c != '[' && c != 'O') return PG_UNKNOWN;
    char s[48];
    size_t n = 0;
    do {
        r = pg_subkey(&c);
        if (r != 1) return r;
        if (n + 1 >= sizeof s) return PG_UNKNOWN;
        s[n++] = (char)c;
    } while (c < 0x40 || c > 0x7e);
    s[n] = 0;
    if (s[0] == '<') {
        char end;
        if (sscanf(s + 1, "%d;%d;%d%c", &m->button, &m->x, &m->y, &end) == 4 &&
            (end == 'M' || end == 'm')) {
            m->release = end == 'm';
            return PG_MOUSE;
        }
    }
    if (!strcmp(s, "M")) {
        unsigned char raw[3];
        for (int i = 0; i < 3; ++i) { r = pg_subkey(&raw[i]); if (r != 1) return r; }
        m->button = (int)raw[0] - 32; m->x = (int)raw[1] - 32; m->y = (int)raw[2] - 32;
        m->release = (m->button & 3) == 3 && !(m->button & 32);
        return PG_MOUSE;
    }
    if (!strcmp(s, "I")) return PG_FOCUS_IN;
    if (!strcmp(s, "O")) return PG_FOCUS_OUT;
    if (!strcmp(s, "A")) return PG_UP;
    if (!strcmp(s, "B")) return PG_DOWN;
    if (!strcmp(s, "C")) return PG_RIGHT;
    if (!strcmp(s, "D")) return PG_LEFT;
    if (!strcmp(s, "3~")) return PG_DELETE;
    if (!strcmp(s, "5~")) return PG_PGUP;
    if (!strcmp(s, "6~")) return PG_PGDN;
    if (!strcmp(s, "H") || !strcmp(s, "1~")) return PG_HOME;
    if (!strcmp(s, "F") || !strcmp(s, "4~")) return PG_END;
    if (!strcmp(s, "200~")) return PG_PASTE_ON;
    if (!strcmp(s, "201~")) return PG_PASTE_OFF;
    return PG_UNKNOWN;
}

static void pg_search(struct pg_view *p, int direction, int again)
{
    if (!p->query[0] || !p->count) return;
    int start = again && p->hit >= 0 ? p->hit + direction : p->top;
    for (int i = 0; i < p->count; ++i) {
        int row = ((start + direction * i) % p->count + p->count) % p->count;
        const struct pg_row *r = &p->line[row];
        /* A match may span two wrapped rows, but must start on this one. */
        const char *at_match = strstr(r->s, p->query);
        if (at_match && (size_t)(at_match - r->s) < r->n) {
            p->hit = row; p->not_found = 0;
            if (pg_index(p)) p->selected = r->topic;
            pg_reveal(p, row);
            return;
        }
    }
    p->not_found = 1;
}

static void pg_run(const char *path, const char *file, int chapter)
{
    struct pg_view p = {.path = path, .file = file, .chapter = chapter,
                        .selected = chapter >= 0 ? chapter : 0, .hit = -1};
    int interrupted = 0, nomem = 0, paste = 0, previous = 0, redraw = 1;
    int last_x = -1, last_y = -1, motion_x = 0, motion_y = 0;
    /* Resolve simple pager preferences in process, without evaluating an
       environment string as a command. Keep the chapter index interactive. */
    if (!pg_index(&p) && ((!file && style_cat) || (file ? style_less_once : style_man_once))) {
        struct winsize w = dimensions();
        p.rows = w.ws_row; p.cols = w.ws_col;
        if (!pg_layout(&p)) { problem(ui_english ? "pager: out of memory" : "内存不足，无法打开分页器。"); return; }
        if ((!file && style_cat) || p.count <= pg_height(&p)) {
            for (int i=0;i<p.count;++i) {
                if ((file ? style_less_numbers : style_man_numbers) &&
                    (!i || p.line[i].number != p.line[i-1].number))
                    printf("%6d ",p.line[i].number);
                fwrite(p.line[i].s,1,p.line[i].n,stdout);
                fputs("\r\n",stdout);
            }
            free(p.line);
            fflush(stdout);
            return;
        }
    }
    pager_active = 1;
    switch_screen(1);
    pager_tracking(1);
    while (!stopping && !done) {
        struct winsize size = dimensions();
        if (p.rows != size.ws_row || p.cols != size.ws_col) redraw = 1;
        if (p.cols != size.ws_col) {
            /* Preserve the original byte position when the terminal reflows. */
            const char *anchor = NULL;
            if (p.cols && !pg_index(&p) && p.count) anchor = p.line[p.top].s;
            p.cols = size.ws_col;
            p.rows = size.ws_row;
            if (!pg_layout(&p)) { nomem = 1; break; }
            if (anchor) {
                for (int i = 0; i < p.count && p.line[i].s <= anchor; ++i) p.top = i;
            }
            p.hit = -1;
            if (pg_index(&p)) pg_select(&p, p.selected);
        }
        p.rows = size.ws_row;
        p.top = pg_clamp(p.top, p.count - pg_height(&p));
        if (p.decay && monotonic_ms() >= p.decay) { p.decay = 0; redraw = 1; }
        if (redraw) pg_draw(&p);
        int wait = -1;
        if (p.decay) {
            int64_t remaining = p.decay - monotonic_ms();
            wait = remaining > 0 ? (int)remaining : 0;
        }
        unsigned char c;
        int ev = input_event(&c, wait);
        redraw = 1;
        if (ev == 0) {
            if (p.gentle && p.decay && p.rows >= 3 && p.cols >= 3) {
                fputs("\0337", stdout);
                pg_draw_row(&p, pg_clamp(p.remnant_y, pg_height(&p)-1), p.cols-1);
                fputs("\033[0m\0338", stdout);
                fflush(stdout);
                redraw = 0;
            }
            p.decay = 0;
            continue;
        }
        if (ev == -1) { done = 1; break; }
        struct pg_mouse m = {0, 0, 0, 0};
        int key = ev < 0 ? PG_RESIZED : c == 27 ? pg_escape(&m) : (int)c;
        if (key == PG_CLOSED) { done = 1; break; }
        if (p.gentle && (key == PG_RESIZED || key == '/' || key == 'n' || key == 'N'))
            p.decay = 0;
        if (key == PG_RESIZED) {
            int stressed = agitation(3);
            int nextcols = dimensions().ws_col;
            if (nextcols != p.cols) pg_resize_trace(&p, nextcols, stressed);
            else if (stressed) pg_retain(&p, p.top, 1);
            continue;
        }
        if (key == PG_PASTE_ON) { paste = 1; continue; }
        if (key == PG_PASTE_OFF) { paste = 0; continue; }
        if (paste && !p.editing) continue;
        if (key == 26 && !paste) { raise(SIGTSTP); continue; }
        if (key == 3 && !paste) { interrupted = 1; break; }
        if (p.editing) {
            size_t n = strlen(p.query);
            if ((key == '\r' || key == '\n') && !paste) {
                p.editing = 0;
                if (!n) strcpy(p.query, p.saved_query);
                pg_search(&p, 1, 0);
            } else if (key == 27 && !paste) {
                p.editing = 0;
                strcpy(p.query, p.saved_query);
            } else if ((key == 127 || key == 8) && !paste) {
                if (n) p.query[ed_back(p.query, n)] = 0;
            } else if (key >= 32 && key < 256 && key != 127 && n + 1 < sizeof p.query) {
                p.query[n] = (char)key;
                p.query[n + 1] = 0;
            }
            continue;
        }
        if (key == 'q') break;
        int index = pg_index(&p), delta = 0, broken = 0;
        if (key == PG_MOUSE) {
            int row = p.top + m.y - 2;
            if (m.release || m.x < 1 || m.y < 1 || m.x > p.cols || m.y > p.rows) continue;
            if (m.button & 64) {
                delta = (m.button & 1) ? 3 : -3;
                broken = agitation(2);
            } else if (m.button & 32) {
                int dx = m.x > last_x ? 1 : m.x < last_x ? -1 : 0;
                int dy = m.y > last_y ? 1 : m.y < last_y ? -1 : 0;
                redraw = 0;
                if (last_x >= 0 && ((dx && dx == -motion_x) || (dy && dy == -motion_y)) &&
                    agitation(2)) {
                    pg_retain(&p, row, 1);
                    redraw = 1;
                }
                if (dx) motion_x = dx;
                if (dy) motion_y = dy;
                last_x = m.x; last_y = m.y;
                continue;
            } else if ((m.button & 3) == 0 && index && m.y > 1 && m.y < p.rows &&
                       row >= 0 && row < p.count) {
                p.selected = p.line[row].topic;
                pg_retain(&p, row, 0);
                pg_change(&p, p.selected);
                continue;
            } else continue;
        } else {
            if (key == previous && key != PG_UNKNOWN) broken = agitation(1);
            previous = key;
            if (key == '/' ) {
                strcpy(p.saved_query, p.query);
                p.query[0] = 0; p.editing = 1; p.not_found = 0;
                continue;
            }
            if (key == 'n' || key == 'N') { pg_search(&p, key == 'n' ? 1 : -1, 1); continue; }
            if (index && (key == '\r' || key == '\n' || key == PG_RIGHT)) {
                pg_retain(&p, p.top, broken);
                pg_change(&p, p.selected);
                continue;
            }
            if (!file && !index && (key == PG_LEFT || key == 127 || key == 8)) {
                p.selected = p.chapter;
                pg_retain(&p, p.top, broken);
                pg_change(&p, -1);
                continue;
            }
            if (key == 'j' || key == PG_DOWN || key == '\r' || key == '\n') delta = 1;
            else if (key == 'k' || key == PG_UP) delta = -1;
            else if (key == ' ' || key == 'f' || key == PG_PGDN || key == 6) delta = pg_height(&p);
            else if (key == 'b' || key == PG_PGUP || key == 2) delta = -pg_height(&p);
            else if (key == 'g' || key == PG_HOME) delta = -p.count;
            else if (key == 'G' || key == PG_END) delta = p.count;
            else continue;
        }
        p.not_found = 0;
        int edge = delta > 0 ? p.top : p.top + pg_height(&p) - 1;
        int next = pg_clamp(p.top + delta, p.count - pg_height(&p));
        pg_turn_trace(&p, next, edge, broken);
        if (index) pg_select(&p, p.selected + delta);
        else p.top = next;
    }
    free(p.line);
    pager_tracking(0);
    pager_active = 0;
    switch_screen(0);
    fflush(stdout);
    if (nomem) problem(ui_english ? "pager: out of memory" : "内存不足，无法打开分页器。");
    if (interrupted) interrupt_echo("pager");
}

static void manual_open(int chapter) { pg_run(NULL, NULL, chapter); }
static void pager_open(const char *path, const char *text) { pg_run(path, text, -1); }
/* The terminal only owns a view of this buffer. A confirmed Write Out is
   the sole operation that changes the session filesystem. */
enum nano_mode { NANO_EDIT, NANO_HELP, NANO_FILENAME, NANO_QUIT, NANO_OVERWRITE, NANO_DONE };
struct nano_buffer {
    char text[SH_CAP], original[SH_CAP], cut[SH_CAP], name[SH_PATH], dest[SH_PATH], status[240];
    size_t pos, dest_pos;
    int file, top, left, goal, help_top, exit_after_write, saved_draft;
    enum nano_mode mode;
    char ghost[64];
    int ghost_row, ghost_col, saved_echo;
    int64_t fade;
};
static size_t nano_start(const char *s, size_t p)
{
    while (p && s[p-1] != '\n') --p;
    return p;
}

static size_t nano_eol(const char *s, size_t p)
{
    return p + strcspn(s + p, "\n");
}

static int nano_row(const struct nano_buffer *v)
{
    int row = 0;
    for (size_t i = 0; i < v->pos; ++i) if (v->text[i] == '\n') ++row;
    return row;
}

static int nano_cell(const char *s, size_t n, int column, size_t *bytes)
{
    int width;
    int k = term_glyph(s, n, &width);
    *bytes = k > 0 ? (size_t)k : 1;
    return *s == '\t' ? 8 - column % 8 : width;
}

static size_t nano_offset(const char *s, size_t n, int limit, int *cells)
{
    size_t i = 0;
    int x = 0;
    while (i < n) {
        size_t bytes;
        int w = nano_cell(s + i, n - i, x, &bytes);
        if (x + w > limit) break;
        i += bytes; x += w;
    }
    *cells = x;
    return i;
}

static int nano_column(const struct nano_buffer *v)
{
    size_t start = nano_start(v->text, v->pos);
    int column;
    nano_offset(v->text + start, v->pos - start, INT_MAX, &column);
    return column;
}

static void nano_vertical(struct nano_buffer *v, int delta)
{
    size_t start = nano_start(v->text, v->pos);
    if (v->goal < 0) v->goal = nano_column(v);
    while (delta > 0) {
        size_t end = nano_eol(v->text, start);
        if (!v->text[end]) break;
        start = end + 1;
        --delta;
    }
    while (delta < 0 && start) { start = nano_start(v->text, start-1); ++delta; }
    int column;
    v->pos = start + nano_offset(v->text + start, nano_eol(v->text, start) - start, v->goal, &column);
}

static int nano_replace(struct nano_buffer *v, size_t first, size_t last, const char *s, size_t n)
{
    size_t old_len = strlen(v->text);
    if (old_len - (last-first) + n >= sizeof v->text) {
        strcpy(v->status, ui_english ? "Buffer full" : "缓冲区已满");
        return 0;
    }
    if (v->saved_echo) { v->fade=0; v->saved_echo=0; }
    if (last > first && experience() >= 2) {
        size_t end = first;
        while (end < last && v->text[end] != '\n' && end-first < 24)
            end = ed_forward(v->text, end, last);
        memcpy(v->ghost, v->text+first, end-first);
        v->ghost[end-first] = 0;
        v->ghost_row = nano_row(v);
        v->ghost_col = nano_column(v);
        v->fade = monotonic_ms() + 430 + experience()*120;
    }
    memmove(v->text + first + n, v->text + last, old_len - last + 1);
    memcpy(v->text + first, s, n);
    v->pos = first + n;
    v->goal = -1;
    return 1;
}

static void nano_draw_line(const char *s, size_t n, int left, int width)
{
    int x = 0;
    size_t i = nano_offset(s, n, left, &x);
    for (; i < n && x < left + width;) {
        size_t k;
        int w = nano_cell(s + i, n - i, x, &k);
        if (x + w > left + width) break;
        if (x >= left && s[i] != '\t') {
            int cells;
            if (term_glyph(s+i,k,&cells) < 0) putchar('?');
            else fwrite(s+i,1,k,stdout);
        } else {
            for (int j = x < left ? left : x; j < x+w; ++j) putchar(' ');
        }
        i += k; x += w;
    }
}

static int nano_modified(const struct nano_buffer *b)
{
    return strcmp(b->text,b->original) != 0;
}

static const char *nano_help_line(int i)
{
    static const char *const en[] = {
        "Type to insert text. Enter starts a new line.",
        "Arrows move. Home / End move within a line.",
        "^O  Write Out. Confirm the filename with Enter.",
        "^X  Exit. Y saves changes, N discards, ^C cancels.",
        "^K  Cut a line. ^U pastes the cut text.",
        "^A / ^E  Start / end of line. PgUp / PgDn scroll.",
        "^ means hold Control. Press ^X to return to editing."
    };
    static const char *const zh[] = {
        "直接输入文字，回车开始新的一行。",
        "方向键移动；Home / End 到本行首尾。",
        "^O 写入。核对文件名，再按回车确认。",
        "^X 退出。有改动时 Y 保存，N 放弃，^C 取消。",
        "^K 剪切整行，^U 粘贴剪下的内容。",
        "^A / ^E 到行首或行尾，PgUp / PgDn 翻页。",
        "^ 表示按住 Ctrl。按 ^X 返回编辑。"
    };
    return i < 7 ? (ui_english ? en[i] : zh[i]) : "";
}

static void nano_bar(int row, const char *s, int width, int reverse)
{
    printf("\033[%d;1H\033[0m%s\033[2K",row,reverse ? "\033[7m" : "");
    pg_piece(s,strlen(s),width,1);
    fputs("\033[0m",stdout);
}

static void nano_draw(struct nano_buffer *b)
{
    struct winsize sz=dimensions();
    int width=sz.ws_col>1 ? sz.ws_col-1 : 1;
    int header=sz.ws_row>=4, keys=sz.ws_row>=7 ? 2 : sz.ws_row>=4 ? 1 : 0;
    int status=sz.ws_row-keys, height=status-1-header;
    if (sz.ws_row==1 && b->mode==NANO_EDIT) height=1;
    int row=nano_row(b), col=nano_column(b);
    if (row<b->top) b->top=row;
    if (height && row>=b->top+height) b->top=row-height+1;
    if (col<b->left) b->left=col;
    if (col>=b->left+width) b->left=col-width+1;
    fputs("\033[?25l",stdout);
    if (header) {
        char label[SH_PATH+84];
        snprintf(label,sizeof label," nano   %s%s%s", b->mode==NANO_HELP ? (ui_english?"Help":"帮助") :
                 *b->name ? b->name : (ui_english?"New Buffer":"新缓冲区"),
                 b->file>=0 && b->file<SH_INITIAL ? (ui_english?" [read only]":" [只读]") : "",
                 nano_modified(b) ? (ui_english?"   Modified":"   已修改") : "");
        nano_bar(1,label,width,1);
    }
    size_t n=strlen(b->text), start=0;
    for (int i=0;i<b->top && start<n;++i) start=nano_eol(b->text,start)+1;
    for (int y=0;y<height;++y) {
        printf("\033[%d;1H\033[0m\033[2K",header+y+1);
        if (b->mode==NANO_HELP) {
            const char *line=nano_help_line(b->help_top+y);
            pg_piece(line,strlen(line),width,1);
        } else if (start<=n) {
            size_t end=nano_eol(b->text,start);
            nano_draw_line(b->text+start,end-start,b->left,width);
            start=end+1;
        }
    }
    int gy=b->ghost_row-b->top, gx=b->ghost_col-b->left+(b->saved_echo ? 0 : 2);
    if (b->mode==NANO_EDIT && b->fade>monotonic_ms() && gy>=0 && gy<height && gx>=0 && gx<width) {
        const char *ink=b->saved_echo ? (color?"\033[2;36m":"\033[2m") :
                                        (color?"\033[38;5;169;48;5;53m":"\033[7m");
        printf("\033[%d;%dH%s",header+gy+1,gx+1,ink);
        size_t used=pg_piece(b->ghost,strlen(b->ghost),width-gx,1);
        if (!b->saved_echo) overprint(b->ghost,used,(unsigned)b->ghost_col);
        fputs("\033[0m",stdout);
    }
    const char *message=b->status, *first, *second;
    if (b->mode==NANO_FILENAME) {
        message=ui_english?"File Name to Write: ":"写入文件名：";
        first=ui_english?"^C Cancel     Enter Write":"^C 取消     回车 写入";
        second=ui_english?"^A Home       ^E End":"^A 行首       ^E 行尾";
    } else if (b->mode==NANO_QUIT || b->mode==NANO_OVERWRITE) {
        message=b->mode==NANO_QUIT ? (ui_english?"Save modified buffer?":"保存对缓冲区的修改？") :
            (ui_english?"File exists. Overwrite?":"文件已存在，覆盖吗？");
        first=ui_english?"Y Yes     N No     ^C Cancel":"Y 是      N 否      ^C 取消";
        second="";
    } else if (b->mode==NANO_HELP) {
        message=ui_english?"Help  (Up / Down to scroll)":"帮助（上下键滚动）";
        first=ui_english?"^X Close Help":"^X 关闭帮助";
        second="";
    } else {
        first=ui_english?"^G Help     ^O Write Out    ^K Cut":"^G 帮助     ^O 写入     ^K 剪切";
        second=ui_english?"^X Exit     ^E End          ^U Paste":"^X 离开     ^E 行尾     ^U 粘贴";
        if (keys==1) first=ui_english?"^O Write   ^X Exit   ^G Help":"^O 写入   ^X 离开   ^G 帮助";
    }
    if (!keys && b->mode==NANO_QUIT) message=ui_english?"Save? Y/N/^C":"保存？Y/N/^C";
    if (!keys && b->mode==NANO_OVERWRITE) message=ui_english?"Overwrite? Y/N/^C":"覆盖？Y/N/^C";
    if (sz.ws_row>1 || b->mode!=NANO_EDIT || *message) nano_bar(status,message,width,b->mode!=NANO_EDIT);
    if (keys) nano_bar(status+1,first,width,0);
    if (keys==2) nano_bar(status+2,second,width,0);
    if (b->mode==NANO_FILENAME) {
        int prefix=0, cursor=0, left=0;
        nano_offset(message,strlen(message),INT_MAX,&prefix);
        if (prefix>width/2) prefix=width/2;
        nano_offset(b->dest,b->dest_pos,INT_MAX,&cursor);
        if (cursor>=width-prefix) left=cursor-(width-prefix)+1;
        printf("\033[%d;%dH\033[K",status,prefix+1);
        nano_draw_line(b->dest,strlen(b->dest),left,width-prefix);
        printf("\033[%d;%dH",status,prefix+cursor-left+1);
    } else if (b->mode==NANO_EDIT && height) {
        printf("\033[%d;%dH",header+row-b->top+1,col-b->left+1);
    }
    fputs("\033[?25h",stdout); fflush(stdout);
}

static void nano_filename(struct nano_buffer *b)
{
    strcpy(b->dest,b->name);
    b->dest_pos=strlen(b->dest);
    b->mode=NANO_FILENAME;
}

/* Hold the last printed glyph of the original line where the first edit
   took place. Its old cell may now contain the new text; leave that intact. */
static void nano_saved_echo(struct nano_buffer *b)
{
    size_t change=0;
    while (b->original[change] && b->original[change]==b->text[change]) ++change;
    size_t start=nano_start(b->original,change), end=nano_eol(b->original,change);
    char separator=b->original[end];
    b->original[end]=0;
    int bytes, width;
    const char *ink=last_printed_glyph(b->original+start,&bytes,&width);
    b->original[end]=separator;
    if (!ink || bytes>=(int)sizeof b->ghost) return;

    int row=0, old_col, current_end;
    for (size_t i=0;i<start;++i) if (b->original[i]=='\n') ++row;
    nano_offset(b->original+start,(size_t)(ink-(b->original+start)),INT_MAX,&old_col);
    size_t line=0;
    for (int i=0;i<row;++i) {
        line=nano_eol(b->text,line);
        if (!b->text[line]) break;
        ++line;
    }
    nano_offset(b->text+line,nano_eol(b->text,line)-line,INT_MAX,&current_end);
    int col=old_col<current_end ? current_end+1 : old_col;
    if (col+width>b->left+(int)dimensions().ws_col-1) return;
    memcpy(b->ghost,ink,(size_t)bytes); b->ghost[bytes]=0;
    b->ghost_row=row; b->ghost_col=col;
    b->saved_echo=1; b->fade=monotonic_ms()+680;
}

static void nano_save(struct nano_buffer *b, int overwrite)
{
    struct sh_path p=sh_resolve(b->dest);
    b->mode=NANO_EDIT;
    if (p.id < -1 || (p.id>=0 && sh_files[p.id].directory)) {
        strcpy(b->status,ui_english?"Invalid filename or directory":"无效的文件名或目录"); return;
    }
    if (p.id>=0 && p.id<SH_INITIAL) {
        strcpy(b->status,ui_english?"Read-only file. Use ^O to write a copy.":"文件只读。按 ^O 以其他文件名写入副本。"); return;
    }
    if (p.id>=0 && p.id!=b->file && !overwrite) { b->mode=NANO_OVERWRITE; return; }
    if (p.id<0 && sh_count==SH_FILES) {
        strcpy(b->status,ui_english?"Practice directory full":"练习目录已满"); return;
    }
    size_t len=strlen(b->text);
    int edited=nano_modified(b);
    if (edited && len && b->text[len-1]!='\n') {
        if (len+1>=SH_CAP) {
            strcpy(b->status,ui_english?"No room for final newline":"空间不足，无法补上末尾换行"); return;
        }
        b->text[len++]='\n'; b->text[len]=0;
    }
    int changed=p.id<0 || strcmp(sh_content(p.id),b->text);
    int id=sh_store(p,b->text,0);
    if (id<0) return;
    if (changed) {
        overwritten_file(sh_files[id].path);
        if (edited && id==sh_draft) {
            if (!b->saved_draft && edited_draft!=id && b->file==id && !b->exit_after_write)
                nano_saved_echo(b);
            b->saved_draft=1;
        }
    }
    strcpy(b->original,b->text);
    strcpy(b->name,b->dest);
    b->file=id;
    snprintf(b->status,sizeof b->status,ui_english?"Wrote %zu byte(s)":"已写入 %zu 字节",len);
    if (b->exit_after_write) b->mode=NANO_DONE;
}

static int nano_open(const char *path)
{
    struct nano_buffer b={.file=-1,.goal=-1};
    if (path) {
        struct sh_path p=sh_resolve(path);
        if (p.id < -1 || (p.id>=0 && sh_files[p.id].directory)) {
            problem(ui_english?"nano: %s: cannot open as a text file":"nano: %s: 无法作为文本打开",path);
            return 0;
        }
        b.file=p.id;
        if (p.id>=0) strcpy(b.text,sh_content(p.id));
        if (strlen(path)<sizeof b.name) strcpy(b.name,path);
        else if (p.id>=0) strcpy(b.name,sh_files[p.id].path);
        else snprintf(b.name,sizeof b.name,"%s%s%s",sh_files[p.parent].path,p.parent==SH_ROOT?"":"/",p.leaf);
    }
    strcpy(b.original,b.text);
    int paste=0, cut_again=0, pending=0, need=0, redraw=1;
    char utf[4];
    switch_screen(1);
    while (!done && !stopping && b.mode!=NANO_DONE) {
        if (redraw) nano_draw(&b);
        redraw=1;
        unsigned char c;
        int64_t left=b.fade-monotonic_ms();
        int ev=input_event(&c,b.fade ? (left>0?(int)left:0) : -1);
        if (!ev) { b.fade=0; continue; }
        if (ev==-1) { done=1; break; }
        if (ev<0) continue;
        struct pg_mouse ignored_mouse={0};
        int key=c==27 ? pg_escape(&ignored_mouse) : c;
        if (key==PG_CLOSED) { done=1; break; }
        if (key==PG_PASTE_ON || key==PG_PASTE_OFF) { paste=key==PG_PASTE_ON; pending=0; continue; }
        if (key==PG_UNKNOWN || key==PG_RESIZED || key==PG_MOUSE || key==PG_FOCUS_IN || key==PG_FOCUS_OUT) continue;
        int extend_cut=cut_again && !paste && key==11;
        cut_again=0;
        if (key==26 && !paste) { raise(SIGTSTP); continue; }
        b.status[0]=0;
        if (b.mode==NANO_HELP) {
            if (key==24 || key==7 || key==27) b.mode=NANO_EDIT;
            else if ((key==PG_DOWN || key==PG_PGDN) && b.help_top<6) ++b.help_top;
            else if ((key==PG_UP || key==PG_PGUP) && b.help_top) --b.help_top;
            continue;
        }
        if (b.mode==NANO_QUIT || b.mode==NANO_OVERWRITE) {
            if (paste) continue;
            if (key=='y' || key=='Y') {
                if (b.mode==NANO_QUIT) nano_filename(&b); else nano_save(&b,1);
            } else if (key=='n' || key=='N') {
                if (b.mode==NANO_QUIT) b.mode=NANO_DONE; else b.mode=NANO_FILENAME;
            } else if (key==3 || key==27) b.mode=NANO_EDIT;
            continue;
        }
        if (b.mode==NANO_FILENAME && !paste) {
            if (key=='\r' || key=='\n') { nano_save(&b,0); continue; }
            if (key==3 || key==27) { b.mode=NANO_EDIT; continue; }
        }
        if (b.mode==NANO_EDIT && !paste) {
            if (key==24) { b.exit_after_write=1; b.mode=nano_modified(&b)?NANO_QUIT:NANO_DONE; continue; }
            if (key==15) { b.exit_after_write=0; nano_filename(&b); continue; }
            if (key==7) { b.mode=NANO_HELP; b.help_top=0; continue; }
            if (key==PG_UP || key==PG_DOWN || key==PG_PGUP || key==PG_PGDN || key==16 || key==14) {
                int page=dimensions().ws_row;
                page=page>4 ? page-4 : 1;
                nano_vertical(&b,key==PG_UP||key==16 ? -1 : key==PG_PGUP ? -page : key==PG_PGDN ? page : 1);
                cut_again=0; continue;
            }
        }
        size_t *pos=b.mode==NANO_FILENAME ? &b.dest_pos : &b.pos;
        char *s=b.mode==NANO_FILENAME ? b.dest : b.text;
        size_t size=strlen(s), first=*pos, last=*pos, n=0;
        const char *piece="";
        b.goal=-1;
        if (!paste && (key==PG_LEFT || key==PG_RIGHT || key==1 || key==5 || key==PG_HOME || key==PG_END)) {
            if (key==PG_LEFT) *pos=ed_back(s,*pos);
            else if (key==PG_RIGHT) *pos=ed_forward(s,*pos,size);
            else if (key==1 || key==PG_HOME) *pos=nano_start(s,*pos);
            else *pos=nano_eol(s,*pos);
            cut_again=0; continue;
        } else if (!paste && (key==8 || key==127)) first=ed_back(s,*pos);
        else if (!paste && (key==4 || key==PG_DELETE)) last=ed_forward(s,*pos,size);
        else if (b.mode==NANO_FILENAME && !paste && key==11) last=size;
        else if (b.mode==NANO_EDIT && !paste && key==11) {
            first=nano_start(s,*pos); last=nano_eol(s,*pos); last+=s[last]=='\n';
            if (!extend_cut) b.cut[0]=0;
            size_t prev=strlen(b.cut);
            if (last-first<sizeof b.cut-prev) {
                memcpy(b.cut+prev,s+first,last-first); b.cut[prev+last-first]=0;
            }
        } else if (b.mode==NANO_EDIT && !paste && key==21) { piece=b.cut; n=strlen(piece); }
        else if (b.mode==NANO_EDIT && (key=='\n' || key=='\r' || key=='\t')) {
            piece=key=='\t'?"\t":"\n"; n=1;
        } else if (key>=32 && key<256 && key!=127) {
            if ((key&0xc0)!=0x80) pending=0;
            if (!pending) {
                if (key<128) need=1;
                else if (key>=0xc2 && key<0xe0) need=2;
                else if (key>=0xe0 && key<0xf0) need=3;
                else if (key>=0xf0 && key<0xf5) need=4;
                else continue;
            }
            utf[pending++]=(char)key;
            if (pending<need) {redraw=0;continue;}
            pending=0;
            int cells;
            if (term_glyph(utf,(size_t)need,&cells)<1) continue;
            piece=utf; n=(size_t)need;
        } else continue;
        cut_again=b.mode==NANO_EDIT && !paste && key==11;
        if (b.mode==NANO_EDIT) nano_replace(&b,first,last,piece,n);
        else if (size-(last-first)+n < sizeof b.dest) {
            memmove(s+first+n,s+last,size-last+1);
            memcpy(s+first,piece,n); *pos=first+n;
        }
        if (paste) redraw=0;
    }
    switch_screen(0);
    fflush(stdout);
    return b.saved_draft;
}

/* A return from the shell leaves the display reader behind. The foreground
   process no longer interprets commands. Only its last scan responds. */
static void displaced_rows(int count, int depth, const char *edge)
{
    struct winsize w = dimensions();
    if (w.ws_row < 8 || w.ws_col < 18) return;
    int top = (int)w.ws_row / 3, bottom = top + 2 + depth;
    if (bottom >= (int)w.ws_row) bottom = (int)w.ws_row - 1;
    int column = (int)w.ws_col / 2 - 3 + count % 7;
    /* Scroll a small DEC region, then shear the neighbouring row using
       insert/delete character. Never leave custom scrolling margins active. */
    printf("\033[%d;%dr\033[%d;1H\033D\033[r", top, bottom, bottom);
    printf("\033[%d;%dH", bottom + 1, column);
    fputs(count % 2 ? "\033[2@" : "\033[2P", stdout);
    fputs(color ? "\033[38;5;183;48;5;53m" : "\033[7m", stdout);
    fputs(end_fragment(edge, 5), stdout);
    fputs("\033[0m", stdout);
    fflush(stdout);
}

/* The scroll thumb indexes the real recording. At the end of input its
   previous position appears to look back through the torn lines. */
struct end_view {
    int tries, shift, mouse_x, mouse_y, dragging, focused, phase, blink;
    unsigned long stop, last_drawn;
    unsigned base;
    size_t feedback_bytes;
    const char *imprint;
    char echo[100];
};

static void draw_end(struct end_view *v, int depth)
{
    struct winsize sz=dimensions();
    int h=sz.ws_row,w=sz.ws_col;
    unsigned long last=v->stop-(unsigned long)v->shift;
    unsigned long floor=v->stop>SESSION_ROWS?v->stop-SESSION_ROWS:0;
    int n=last-floor>SC_LINES?SC_LINES:(int)(last-floor);
    const char *rows[SC_LINES];
    for(int i=0;i<n;++i) rows[i]=recording[(last-(unsigned long)n+(unsigned long)i)%SESSION_ROWS];
    /* Latch the new range only when the scrollback reader actually moves. */
    if(last!=v->last_drawn) {
        scanout(rows,n,0,0,h,w,color);
        v->last_drawn=last;
    }
    int load=(int)v->base+v->tries;
    if(load>14) load=14;
    sc_invalidate();
    scanout(rows,n,(unsigned long)load,v->feedback_bytes+(size_t)v->tries*170,h,w,color);
    if(w<16 || h<6) { fflush(stdout); return; }
    if(v->tries || v->phase>1) displaced_rows(v->tries+v->phase,depth,v->echo);
    if(v->shift && n) {
        printf("\033[2;1H\033[7m");
        pg_piece(rows[n-1],strlen(rows[n-1]),w-3,1);
        fputs("\033[0m",stdout);
    }
    int stage=v->tries<3 ? 0 : v->tries<5 ? 1 : v->tries<8 ? 2 : 3;
    if(stage) {
        int boxw=(stage==1 ? w/2 : w*4/5), boxh=stage==1 ? 3 : stage==2 ? h/3 : h/2;
        if(boxw>110) boxw=110;
        if(boxh>27) boxh=27;
        if(boxh<2) boxh=2;
        int left=(w-boxw)/2, top=(h-boxh)/2;
        int gx=200*v->mouse_x/w-100, gy=200*v->mouse_y/h-100;
        /* Scroll, typing, and the original written line each feed a different
           byte range of the same damaged frame. */
        char signal_text[2*SC_BYTES+sizeof v->echo+3];
        snprintf(signal_text,sizeof signal_text,"%.*s\n%.*s\n%s",SC_BYTES,v->imprint,
                 SC_BYTES,n?rows[n-1]:"",v->echo);
        develop_glass(signal_text,stage,gx,gy,v->blink);
        show_glass(top+1,left+1,boxw,boxh);
        printf("\033[%d;%dH%s",top+boxh+1,left+1,color?"\033[38;5;138m":"\033[2m");
        fputs(end_fragment(v->phase%3==1 ? v->imprint : v->echo,boxw-1),stdout); fputs("\033[0m",stdout);
    }
    int maxshift=(int)(v->stop-floor)-1;
    int thumb=maxshift>0 ? h-1-(h-1)*v->shift/maxshift : h-1;
    reader_edge(h,w,h,thumb);
    fflush(stdout);
}

static void final_reader(const char *reason, unsigned field, size_t bytes_written)
{
    int depth=experience();
    if(!strcmp(reason,"^D")) record("^D");
    if(!field) emit("logout");
    publish_directory(1); fflush(stdout);
    struct winsize sz=dimensions();
    struct end_view v={.focused=1,.mouse_x=sz.ws_col/2,.mouse_y=sz.ws_row/2,.stop=next_row,
        .last_drawn=field ? next_row : ULONG_MAX,.base=field ? field : 2,.feedback_bytes=bytes_written};
    v.imprint = *sh_mark ? sh_mark : shell_cwd();
    if (!*sh_mark) {
        for (int i=1;i<=ed_count;++i) {
            const char *cmd=ed_history[(ed_serial-(unsigned long)i)%ED_HISTORY];
            if (strcmp(cmd,reason) && strcmp(cmd,"exit") && strcmp(cmd,"logout")) {
                v.imprint=cmd; break;
            }
        }
    }
    snprintf(v.echo,sizeof v.echo,"%s",reason);
    int echoes=0;
    if(field) {
        /* The pixels, scroll thumb, and retained line range are already on
           screen. Only the input routing changes when the feed saturates. */
        final_input=1;
        final_tracking(1);
    }
    char typed[96]="", rune[4];
    int bytes=0, need=0, motion=0;
    size_t held=0;
    int64_t due=monotonic_ms()+(depth?800:2200), painted=0;
    int maxshift=(int)(v.stop>SESSION_ROWS?SESSION_ROWS:v.stop)-1;
    int paste=0;
    while(!stopping && !done) {
        int64_t now=monotonic_ms();
        int wait=!v.focused || (!alt_screen && !depth && !v.tries) ? -1 :
                 due>now?(int)(due-now):0;
        unsigned char c;
        int ev=input_event(&c,wait);
        if(ev==-1) { done=1; break; }
        int dirty=0,attempt=0,beats=0;
        if(ev==1) {
            struct pg_mouse m={0};
            int k=c==27?pg_escape(&m):c;
            if(k==PG_CLOSED) { done=1; break; }
            if(k==PG_PASTE_ON || k==PG_PASTE_OFF) { paste=k==PG_PASTE_ON; continue; }
            if(k==PG_FOCUS_OUT) { v.focused=0; retry_line.count=0; continue; }
            if(k==PG_FOCUS_IN) { v.focused=1; dirty=1; }
            else if(k==PG_MOUSE) {
                sz=dimensions();
                if(m.x<1 || m.x>sz.ws_col || m.y<1 || m.y>sz.ws_row) continue;
                v.mouse_x=m.x; v.mouse_y=m.y;
                if(m.release) { v.dragging=0; continue; }
                if(m.button&64) {
                    v.shift+=(m.button&1)?-3:3;
                    dirty=attempt=1;
                } else if((m.button&3)==0 && !(m.button&32)) {
                    v.dragging=m.x>=sz.ws_col-2;
                    dirty=attempt=1;
                } else if(m.button&32) {
                    if(++motion<3 || now-painted<150) continue;
                    motion=0; dirty=1;
                }
                if(v.dragging)
                    v.shift=(int)((long)(sz.ws_row-m.y)*maxshift/(sz.ws_row>1?sz.ws_row-1:1));
            } else if(k==PG_UP || k==PG_DOWN || k==PG_PGUP || k==PG_PGDN) {
                int delta=k==PG_UP?1:k==PG_DOWN?-1:k==PG_PGUP?sz.ws_row:-sz.ws_row;
                v.shift+=delta; dirty=attempt=1;
            } else if(k==PG_RESIZED) dirty=1;
            else if(k==26 && !paste) { raise(SIGTSTP); continue; }
            else if(!paste && (k==3 || k==4 || k==13 || k==10 || k==127 || k==8)) {
                if(held) snprintf(v.echo,sizeof v.echo,"%s",typed);
                else if(k==3 || k==4) snprintf(v.echo,sizeof v.echo,"^%c",k==3?'C':'D');
                if(k==8 || k==127) { if(held) held=ed_back(typed,held); }
                else held=0;
                typed[held]=0; bytes=0;
                dirty=attempt=1;
            } else if(k>=32 && k<=255 && k!=127) {
                if((k&0xc0)!=0x80) bytes=0;
                if(!bytes) {
                    if(k<128) need=1;
                    else if(k>=0xc2 && k<0xe0) need=2;
                    else if(k>=0xe0 && k<0xf0) need=3;
                    else if(k>=0xf0 && k<0xf5) need=4;
                    else continue;
                }
                rune[bytes++]=(char)k;
                if(bytes<need) continue;
                bytes=0;
                int cells;
                if(term_glyph(rune,(size_t)need,&cells)<1) continue;
                if(held+(size_t)need<sizeof typed) {
                    memcpy(typed+held,rune,(size_t)need);
                    held+=(size_t)need;typed[held]=0;
                }
                snprintf(v.echo,sizeof v.echo,"%s",typed);
                dirty=now-painted>=140;
            }
        } else if(ev<0) dirty=1;
        else {
            ++v.phase;
            v.blink=v.blink?0:(v.tries>=3 && !draw_lots(3));
            if(v.blink && v.tries>=5 && !draw_lots(3)) beats=5;
            dirty=1;
        }
        int hit_end=v.shift<0 || v.shift>maxshift;
        if(v.shift<0) v.shift=0;
        if(v.shift>maxshift) v.shift=maxshift;
        if(attempt) {
            if(v.tries<128) ++v.tries;
            if(v.tries==3) beats=3;
            if(v.tries>=4 && hit_end) beats=6;
            if(v.tries==8 || (v.tries>8 && agitation(1))) beats=8;
        }
        if(!dirty) continue;
        if(!alt_screen && echoes<2) {
            /* An explicit logout also starts on the primary screen. The
               outgoing line first leaves two increasingly displaced tails. */
            int cols=screen_cols();
            const char *edge=end_fragment(v.imprint,echoes ? 8 : 3);
            if(cols>12) printf("\r\033[%dG%s%s\033[0m\r\n",cols/3+echoes,
                               color ? "\033[38;5;73m" : "\033[2m",edge);
            fflush(stdout);
            ++echoes;
            due=monotonic_ms()+820;
            continue;
        }
        if(!final_input) {
            switch_screen(1); final_input=1; final_tracking(1);
            if(depth>=2) slip_window();
        }
        draw_end(&v,depth);
        if(beats && v.focused) {
            sz=dimensions();
            int row=hit_end && v.shift ? 2 : sz.ws_row-1;
            const char *line=v.shift ? recording[(v.stop-1-(unsigned long)v.shift)%SESSION_ROWS] : v.imprint;
            retransmit(line,row,hit_end ? sz.ws_col-12 : sz.ws_col/2,beats);
        }
        painted=monotonic_ms();
        due=painted+(v.blink?330:1300+(int)draw_lots(2500));
    }
}
static void manual_reference(const char *cmd)
{
    static const char *const utilities[] = {
        "cat", "cd", "cmp", "cp", "cut", "echo", "getconf", "grep", "head", "ls", "pwd", "sort", "tail", "uname", "uniq", "wc", NULL
    };
    if (!strcmp(cmd,"nano") || !strcmp(cmd,"pico")) {
        fputs("\033]8;;https://www.nano-editor.org/dist/latest/nano.html\033\\",stdout);
        fputs(ui_english?"GNU nano manual":"GNU nano 手册",stdout);
        fputs("\033]8;;\033\\\r\n",stdout);
        return;
    }
    for (int i = 0; utilities[i]; ++i) {
        if (strcmp(utilities[i], cmd)) continue;
        printf("\033]8;;https://pubs.opengroup.org/onlinepubs/9799919799/utilities/%s.html\033\\", cmd);
        printf(ui_english ? "POSIX manual · %s" : "POSIX 手册 · %s", cmd);
        fputs("\033]8;;\033\\\r\n", stdout);
        break;
    }
}

int main(int argc, char **argv)
{
    const char *language = getenv("NEWBIE_SHELL_LANG");
    if (!language || !*language) language = getenv("LC_ALL");
    if (!language || !*language) language = getenv("LC_MESSAGES");
    if (!language || !*language) language = getenv("LANG");
    ui_english = !language || strncmp(language, "zh", 2);
    audible = argc == 2 && !strcmp(argv[1], "--bell");
    if (argc == 2 && !strcmp(argv[1], "--version")) { puts("newbie-shell 1.2.1"); return 0; }
    if (argc != 1 && !audible && !(argc == 2 && !strcmp(argv[1], "-i"))) {
        int help = argc == 2 && !strcmp(argv[1], "--help");
        fputs(ui_english ?
              "usage: newbie-shell [-i | --bell]\nInteractive *nix practice shell. Type man to browse, or hint for guidance.\n"
              "Display: NEWBIE_SHELL_GLYPHS=auto|basic|utf8|extended   Language: NEWBIE_SHELL_LANG=en|zh\n" :
              "用法：newbie-shell [-i | --bell]\n交互式 Unix 练习 shell。man 翻阅手册，hint 查看当前建议。\n"
              "显示字符集  NEWBIE_SHELL_GLYPHS=auto|basic|utf8|extended    教程语言  NEWBIE_SHELL_LANG=zh|en\n",
              help ? stdout : stderr);
        return help ? 0 : 2;
    }
    const char *term = getenv("TERM");
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO) || (term && !strcmp(term, "dumb"))) {
        fputs(ui_english ? "newbie-shell: interactive terminal required.\n" : "newbie-shell：请在交互式终端中运行。\n",stderr);
        return 1;
    }
    setlocale(LC_CTYPE, "");
    int declared_utf8 = utf8_locale();
    if (!declared_utf8) {
        const char *const locales[] = {"C.UTF-8", "UTF-8", "en_US.UTF-8"};
        for (size_t i = 0; i < sizeof locales / sizeof *locales && !utf8_locale(); ++i)
            setlocale(LC_CTYPE, locales[i]);
    }
    if (!utf8_locale()) { fputs(ui_english ? "newbie-shell: UTF-8 locale required.\n" : "请使用 UTF-8 区域设置。\n", stderr); return 1; }
    const char *program = getenv("TERM_PROGRAM");
    apple_terminal = program && !strcmp(program, "Apple_Terminal") &&
                     !getenv("TMUX") && !getenv("STY");
    identify_frontend();
    if (!select_glyphs(declared_utf8)) return 2;
    static char buffer[32768];
    setvbuf(stdout, buffer, _IOFBF, sizeof buffer);
    if (tcgetattr(STDIN_FILENO, &original) < 0) { perror("tcgetattr"); return 1; }
    const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGWINCH, SIGTSTP};
    for (size_t i = 0; i < sizeof signals / sizeof *signals; ++i)
        if (listen_for(signals[i], catch_signal) < 0) { perror("sigaction"); return 1; }
    atexit(leave_terminal);
    if (!enter_terminal()) { perror("tcsetattr"); return 1; }

    color = !*style_env("NO_COLOR") && (frontend == FE_APPLE || frontend == FE_KITTY ||
            frontend == FE_ITERM || frontend == FE_CONTOUR || *style_env("COLORTERM") ||
            (term && (strstr(term,"256") || strstr(term,"direct"))));
    init_teaching_ink();
    if (frontend != FE_ANSI && gethostname(real_host, sizeof real_host - 1) == 0) {
        if (!getcwd(real_directory, sizeof real_directory)) real_directory[0] = 0;
    }
    env_style_init();
    shell_init();
    publish_directory(0);
    trace_for(index_path, 1)->accent = 1;
    note(ui_english ? "newbie-shell   The cursor waits after the shell prompt. Type your commands there."
                    : "newbie-shell   光标前面那串文字叫提示符。光标停在那里，就轮到你输入。");
    note(ui_english ? "Lines marked # give instructions. Type the indented example at the cursor. Skip its leading spaces."
                    : "带 # 的行是操作说明。照着缩进的示例，在光标处输入命令，开头的空格可以省略。");
    note(ui_english ? "Backspace fixes a letter. Return (Enter) runs the command. Type hint to see the step again or man for the handbook."
                    : "打错字可以按退格键修改，按回车键（Return 或 Enter）执行。输入 hint 重看当前步骤，输入 man 翻手册。");
    show_hint();
    while (!done && !stopping) {
        char line[ED_BYTES], prompt[ED_BYTES + sizeof style_plain];
        int result = edit_line(line, sizeof line);
        if (result < 0) break;
        if (result == 0) { final_reader("^D",0,0); continue; }
        if (result == 2) {
            char cancelled[ED_BYTES + 4];
            snprintf(cancelled, sizeof cancelled, "%s^C", line);
            if (line[0]) record(cancelled);
            interrupt_echo("intr");
            record("^C");
            continue;
        }
        if (line[strspn(line, " \t")] == '\0') continue;
        snprintf(prompt, sizeof prompt, "%s%s", style_prompt_text(), line);
        record(prompt);
        command_end = next_row;
        take_snapshot();
        publish_directory(0);
        shell_mark('C');
        shell_run(line);
        publish_directory(0);
        if (following) follow_log();
        shell_mark('D');
    }
    leave_terminal();
    return stopping ? 128 + stopping : 0;
}
