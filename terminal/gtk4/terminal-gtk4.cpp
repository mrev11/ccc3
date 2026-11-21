
/*
 *  CCC - The Clipper to C++ Compiler
 *  Copyright (C) 2005 ComFirm BT.
 *
 *  This library is free software; you can redistribute it and/or
 *  modify it under the terms of the GNU Lesser General Public
 *  License as published by the Free Software Foundation; either
 *  version 2 of the License, or (at your option) any later version.
 *
 *  This library is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 *  Lesser General Public License for more details.
 *
 *  You should have received a copy of the GNU Lesser General Public
 *  License along with this library; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifdef _UNIX_
  #include <sys/times.h>
#else
  #include <windows.h>
#endif

#ifdef WINDOWS
  #define THREAD_ENTRY  __stdcall
#else
  #define THREAD_ENTRY  /*nothing*/
#endif


#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <pango/pango.h>
#include <gdk/gdk.h>
#include <gtk/gtk.h>

#include <screenbuf.h>
#include <ansi_rgb.h>
#include <utf8conv.h>

#ifdef _UNIX_
  static pthread_mutex_t mutex_inv=PTHREAD_MUTEX_INITIALIZER;
  static void invalidate_lock(){pthread_mutex_lock(&mutex_inv);}
  static void invalidate_unlock(){pthread_mutex_unlock(&mutex_inv);}
#else
  static HANDLE mutex_inv=CreateMutex(0,0,0);
  static void invalidate_lock(){WaitForSingleObject(mutex_inv,INFINITE);}
  static void invalidate_unlock(){ReleaseMutex(mutex_inv);}
#endif

static const char *host="127.0.0.1";
static int port=55000;

screenbuf *screen_buffer=0;
static int wwidth=0;
static int wheight=0;
static int dirty_size=0;

static int invtop=9999,invlef=9999,invbot=0,invrig=0;
static int dirty_buffer=0;

static int cursor_x=10;
static int cursor_y=10;
static int cursor_onoff=1;
static int cursor_state=0;
static int cursor_focus=0;
static int dirty_curpos=0;
static unsigned cursor_tick=0;

static char *caption=0;
static int dirty_caption=0;


static GtkWidget *gtkwindow;
static GtkTextBuffer *gtkbuffer;


extern void tcpio_ini(const char*,int);
extern THREAD_ENTRY void *tcpio_thread(void*);
extern void tcpio_sendkey(int);
extern void xsigset_handlers();

extern void setcursor(int x,int y);
extern void setcursoroff(void);
extern void setcursoron(void);
extern void invalidate(int,int,int,int);
extern int  keycode_gtk(int,int);
extern void fontspec(const char *envname, char **fontface, int *fontsize);
extern char *termicon();

#ifndef GDK_KEY_Delete
//compatibility
#define GDK_KEY_Delete         GDK_Delete
#define GDK_KEY_KP_Delete      GDK_KP_Delete
#endif


//---------------------------------------------------------------------------
static unsigned gettickcount(void)
{
  #ifdef _UNIX_
    struct tms buf;
    return (unsigned)times(&buf)*10;
  #else
    return GetTickCount();
  #endif
}

//---------------------------------------------------------------------------
static void sleep(int ms)
{
    if(ms>0)
    {
      #ifdef _UNIX_
        struct timeval t;
        t.tv_sec=ms/1000;
        t.tv_usec=(ms%1000)*1000;
        select(0,NULL,NULL,NULL,&t);
      #else
        Sleep( ms );
      #endif
    }
}

//---------------------------------------------------------------------------
static void set_font()
{
    //Peldak a font megadasara
    //linux  :   export CCCTERM_GTKFONTSPEC="Monospace 12"
    //windows:   set CCCTERM_GTKFONTSPEC=Monospace 12
    //windows:   set CCCTERM_GTKFONTSPEC=Courier New 15

    char cssfont[1024];
    char *fontface;
    int fontsize;
    fontspec("CCCTERM_GTKFONTSPEC",&fontface,&fontsize); //environment
    sprintf(cssfont,"textview { font-family: %s; font-size: %dpt; }",fontface,fontsize);
    //printf("FONT [%s]\n",cssfont);fflush(0);
    GtkCssProvider *provider;
    provider=gtk_css_provider_new();
    gtk_css_provider_load_from_data(provider,cssfont,-1);
    gtk_style_context_add_provider_for_display(
        gdk_display_get_default(),
        GTK_STYLE_PROVIDER(provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION );
    g_object_unref(provider);
}


//---------------------------------------------------------------------------
static void set_icon()
{
    const char *icon_name="ccc";
    if( getenv("CCCTERM_ICON") )
    {
        // kiterjesztes nelkul: pl 'ccc' vagy 'konto'
        icon_name=strdup(getenv("CCCTERM_ICON"));
    }

    // 1. lekérjük az alapértelmezett képernyőhöz tartozó ikontémát
    // 2. hozzáadjuk a saját mappáinkat (amikben a 'hicolor' mappa található)
    // 3. ellenőrizzük megtalalható-e valahol az ikon
    // 4. hozzáadjuk az ikont az ablakhoz

    GtkIconTheme *icon_theme = gtk_icon_theme_get_for_display(gdk_display_get_default()); // DEFAULT DISPLAY
    if( getenv("CCCDIR") )
    {
        char icon_path[1024];
        sprintf(icon_path,"%s/usr/icons",getenv("CCCDIR"));
        gtk_icon_theme_add_search_path(icon_theme,icon_path);
    }
    if( getenv("CCCTERM_ICONPATH") )
    {
        gtk_icon_theme_add_search_path(icon_theme,getenv("CCCTERM_ICONPATH"));
    }

    if (!gtk_icon_theme_has_icon(icon_theme,icon_name))
    {
        g_printerr("icon file not found in icon theme:[%s]\n",icon_name);
    }
    else
    {
        gtk_window_set_icon_name(GTK_WINDOW(gtkwindow),icon_name);
    }
}


//---------------------------------------------------------------------------------
static int ANSIRGB(int x)
{
    int r,g,b;
    ansi_rgb(x,&r,&g,&b);
    return (r<<16)|(g<<8)|b;
}

//---------------------------------------------------------------------------------
static GtkTextTag *lookup_tag(int fg, int bg)
{
    GtkTextTagTable *tagtable=gtk_text_buffer_get_tag_table(gtkbuffer);

    char name[32];
    sprintf(name,"tag_%x_%x",fg,bg);
    GtkTextTag *t=gtk_text_tag_table_lookup(tagtable,name);
    if( t )
    {
        //printf("found: %s\n",name);
        return t;
    }
    char rgb_fg[128]; sprintf(rgb_fg,"#%06x",ANSIRGB(fg));
    char rgb_bg[128]; sprintf(rgb_bg,"#%06x",ANSIRGB(bg));
    //printf("fg %d %s bg %d %s \n", fg, rgb_fg, bg, rgb_bg);
    return gtk_text_buffer_create_tag(gtkbuffer,name,"foreground",rgb_fg,"background",rgb_bg,NULL);
}


//----------------------------------------------------------------------------
static void setattr(int y, int x1, int x, int attr)  //[x1,x)-be attr
{
    int fg=255 & (attr>>0);
    int bg=255 & (attr>>8);
    GtkTextTag *tag=lookup_tag(fg,bg);

    GtkTextIter iter1, iter2;
    gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter1,y,x1);
    gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter2,y,x);
    gtk_text_buffer_apply_tag(gtkbuffer,tag,&iter1,&iter2);
}

//----------------------------------------------------------------------------
static void set_attrs_line(int y)
{
    GtkTextIter iter1,iter2;

    //elobb minden tagot torol
    gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter1,y,0);
    gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter2,y,wwidth);
    gtk_text_buffer_remove_all_tags(gtkbuffer,&iter1,&iter2);

    //minden tagot ujra beallit
    int x1=0,x;
    screencell *cell=screen_buffer->cell(x1,y);
    int attr=cell->getattr();
    for(x=1; x<wwidth; x++)
    {
        cell=screen_buffer->cell(x,y);
        if( cell->getattr()!=attr )
        {
            setattr(y,x1,x,attr); //[x1,x)-be attr
            x1=x;
            attr=cell->getattr();
        }
    }
    setattr(y,x1,x,attr); //[x1,x)-be attr
}

//----------------------------------------------------------------------------
static void paint(int top, int lef, int bot, int rig)
{
    int x,y;
    for( y=top; y<=bot; y++) //ciklus a dirty rect soraira
    {
        //1) magvaltozott szoveg csereje

        int i=0;
        wchar_t buf[1024];
        for(x=lef; x<=rig; x++)
        {
            screencell *cell=screen_buffer->cell(x,y);
            int c=cell->getchar();
            if( !g_unichar_validate(c) || c<32 )
            {
                c='@';
            }
            buf[i++]=c;
        }
        unsigned reslen;
        char *p_utf8=wchar_to_utf8(buf,rig-lef+1,&reslen);

        GtkTextIter iter1,iter2;
        gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter1,y,lef);
        gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter2,y,rig+1);
        gtk_text_buffer_delete(gtkbuffer,&iter1,&iter2);
        gtk_text_buffer_insert(gtkbuffer,&iter2,p_utf8,reslen);
        free(p_utf8);

        //2) attributumok beallitasa az egesz sorban

        set_attrs_line(y);
    }
}

//----------------------------------------------------------------------------
static void blink(int flag)  //bg<->fg valtogatos kurzor
{
    //printf("BLINK[%d][%d][%d]\n",flag,cursor_onoff,cursor_state);

    static int prevx=0;
    static int prevy=0;

    if( flag )
    {
        if( cursor_state && prevy!=cursor_y )
        {
            set_attrs_line(prevy);
        }
        screencell *cell=screen_buffer->cell(cursor_x,cursor_y);
        int fg=cell->get_fg();
        int bg=cell->get_bg();

        //fordit
        cell->set_fg(bg);
        cell->set_bg(fg);

        set_attrs_line(cursor_y);

        //vissza
        cell->set_fg(fg);
        cell->set_bg(bg);

        prevx=cursor_x;
        prevy=cursor_y;
        cursor_state=1;
    }
    else if(cursor_state)
    {
        set_attrs_line(prevy);
        cursor_state=0;
    }

    cursor_tick=gettickcount();
}

//----------------------------------------------------------------------------
void invalidate(int t, int l, int b, int r)
{
    //printf("invalidate(%d,%d,%d,%d)",t,l,b,r);
    invalidate_lock();
    if(t<invtop) invtop=t;
    if(l<invlef) invlef=l;
    if(b>invbot) invbot=b;
    if(r>invrig) invrig=r;
    dirty_buffer=1;
    invalidate_unlock();
    //printf("!\n");
}


//----------------------------------------------------------------------------
static void invalidate_gtk()
{
    //printf("invalidate_gtk()");
    invalidate_lock();
    paint(invtop,invlef,invbot,invrig);
    invtop=9999;
    invlef=9999;
    invbot=0;
    invrig=0;
    dirty_buffer=0;
    invalidate_unlock();
    //printf("!\n");
}


//---------------------------------------------------------------------------
void setcaption(char *cap)
{
    //printf("setcaption(%s)",cap);
    invalidate_lock();
    char buf[256];
    buf[0]='/';
    strncpy(buf+1,cap,200);
    strcat(buf,"/");
    free(caption);
    caption=strdup(buf);
    dirty_caption=1;
    invalidate_unlock();
    //printf("!\n");
}

//---------------------------------------------------------------------------
static void setcaption_gtk()
{
    //printf("setcaption_gtk()");
    invalidate_lock();
    gtk_window_set_title(GTK_WINDOW(gtkwindow),caption);
    dirty_caption=0;
    invalidate_unlock();
    //printf("!\n");
}


//----------------------------------------------------------------------------
void setwsize(int x, int y)
{
    //printf("setwsize(%d,%d)",x,y);
    invalidate_lock();
    wwidth=x;
    wheight=y;
    cursor_x=0;
    cursor_y=0;

    if(screen_buffer)
    {
        delete screen_buffer;
    }
    screen_buffer=new screenbuf(wwidth,wheight);

    invtop=0;
    invlef=0;
    invbot=wheight-1;
    invrig=wwidth-1;
    cursor_focus=1;
    dirty_buffer=1;
    dirty_size=1;

    invalidate_unlock();
    //printf("!\n");
}


//----------------------------------------------------------------------------
static void setwsize_gtk(GtkWidget *view)
{
    //printf("setwsize_gtk()");
    invalidate_lock();

    if( wwidth==0 || wheight==0 )
    {
        if( getenv("CCCTERM_SIZE") )
        {
            sscanf(getenv("CCCTERM_SIZE"),"%dx%d",&wwidth,&wheight);
        }
        if( wwidth==0 || wheight==0 )
        {
            wwidth=80;
            wheight=25;
        }
        screen_buffer=new screenbuf(wwidth,wheight);
    }

    //ablakmeret:
    //a meretet az hatarozza meg, hogy mennyi text van benne
    //elore feltoltjuk annyi szoveggel, amekkoranak lennie kell,
    //es kesobb nem engedjuk valtoztatni a szoveg mennyiseget.
    //vigyazni kell, hogy a szovegbe ne keruljon linefeed,
    //mert az megvaltoztatja a sorok szamat es meretet,
    //pl. egy sorban nem lehet az lf utanra pozicionalni.

    GtkTextIter iter1,iter2;
    gtk_text_buffer_get_iter_at_offset(gtkbuffer,&iter1,0);
    gtk_text_buffer_get_iter_at_offset(gtkbuffer,&iter2,-1);
    gtk_text_buffer_delete(gtkbuffer,&iter1,&iter2);

    int i;
    char *buf=(char*)malloc(wwidth);
    for(i=0;i<wwidth;i++)buf[i]=' ';
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_offset(gtkbuffer,&iter,0);
    GtkTextTag *tag=lookup_tag(7,0); // w/n
    for( i=0; i<wheight-1; i++ )
    {
        gtk_text_buffer_insert_with_tags(gtkbuffer,&iter,buf,wwidth,tag,(char*)NULL);
        gtk_text_buffer_insert(gtkbuffer,&iter,"\n",1);
    }
    gtk_text_buffer_insert_with_tags(gtkbuffer,&iter,buf,wwidth,tag,(char*)NULL); //utolso sor \n nelkul
    free(buf);

    //kezdo kurzor pozicio
    gtk_text_iter_set_line(&iter,cursor_y);
    gtk_text_iter_set_line_offset(&iter,cursor_x);
    gtk_text_buffer_place_cursor(gtkbuffer,&iter);

    dirty_size=0;


    char sample[1024];
    memset(sample,'M',wwidth);
    sample[wwidth]=0;
    PangoLayout *layout = gtk_widget_create_pango_layout(GTK_WIDGET(view),sample);
    int width, height;
    pango_layout_get_pixel_size(layout, &width, &height);
    g_object_unref(layout);
    gtk_widget_set_size_request(GTK_WIDGET(view),width+1,-1);

    invalidate_unlock();
    //printf("!\n");
}

//----------------------------------------------------------------------------
void setcursor(int x, int y)
{
    //printf("setcursor(%d,%d)",x,y);
    invalidate_lock();
    cursor_x=x;
    cursor_y=y;
    dirty_curpos=1;
    invalidate_unlock();
    //printf("!\n");
}

//----------------------------------------------------------------------------
static void setcursor_gtk()
{
    //printf("setcursor_gtk()");
    invalidate_lock();
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_line_offset(gtkbuffer,&iter,cursor_y,cursor_x);
    gtk_text_buffer_place_cursor(gtkbuffer,&iter);
    if(cursor_onoff)
    {
        blink(1);
    }
    dirty_curpos=0;
    invalidate_unlock();
    //printf("!\n");
}


//----------------------------------------------------------------------------
void setcursoroff()
{
    //printf("setcursoroff()");
    cursor_onoff=0;
    //printf("!\n");
}


//----------------------------------------------------------------------------
void setcursoron()
{
    //printf("setcursoron()");
    cursor_onoff=1;
    //printf("!\n");
}


//----------------------------------------------------------------------------------------
static void cb_clipboard(
        GObject *source_object,
        GAsyncResult *result,
        gpointer user_data)
{
    GdkClipboard *clipboard=GDK_CLIPBOARD(source_object);
    GError *error=NULL;
    char *txt=gdk_clipboard_read_text_finish(clipboard,result,&error);

    if( error!=NULL)
    {
        g_printerr("Clipboard error: %s\n", error->message);
        g_error_free(error);
        return;
    }
    else if( txt==NULL )
    {
        // üres vagy nem szöveges tartalom
        return;
    }

    //printf("CLIPBOARD: %s\n",txt);

    int len=strlen(txt);
    for( int i=0; i<len; )
    {
        unsigned ucs=0;
        i+=utf8_to_ucs(txt+i,&ucs);
        if( ucs )
        {
            if( ucs==10 )
            {
                ucs=13;
            }
            tcpio_sendkey(ucs);
        }
    }
    g_free(txt);
}


//----------------------------------------------------------------------------------------
static gboolean cb_key_pressed(
        GtkEventControllerKey *controller,
        guint keyval,
        guint hwkeycode,
        GdkModifierType modstate,
        gpointer user_data)
{
    int code=0;
    const char *name = gdk_keyval_name(keyval);
    unsigned unicode = gdk_keyval_to_unicode(keyval);

    int state=0;
    if( modstate & GDK_SHIFT_MASK   ){ state|=1;  }
    if( modstate & GDK_CONTROL_MASK ){ state|=2;  }
    if( modstate & GDK_ALT_MASK     ){ state|=4;  }

    if( strstr(name,"Menu")    ) {return 1;}
    if( strstr(name,"Super")   ) {return 1;}
    if( strstr(name,"Control") ) {return 1;}
    if( strstr(name,"Alt")     ) {return 1;}
    if( strstr(name,"Shift")   ) {return 1;}
    if( strstr(name,"Arabic")  ) {return 1;} //CAPSLOCK
    if( strstr(name,"Num")     ) {return 1;} //NUMLOCK

    // Az event->string-nek a karakternek megfelelo
    // UTF-8 stringet kellene tartalmaznia.
    // Linuxon ez igy is van, Windowson azonban az
    // event->string-ben a Latin2 kodolasu karakter van
    // (raadasul a kulonbozo windowsokon nem egyforman).
    // Azt hiszem, valami kornyezeti valtozo alapjan dont
    // a GTK, hogy milyen kodolasu legyen a string,
    // pl. Linuxon is el lehet rontani, ha a LANG-ot
    // valami UTF-8-tol kulonbozore allitom.
    // Nem jovok ra, hogy windowson mit kell beallitani.
    // A billentyunevek invariansnak latszanak.
    // Ideiglenes megoldas: legalabb a magyar legyen biztosan jo.

    if( (int)strlen(name)<6 )
    {
        // nem magyar ekezetes
    }
    else if( !strcmp(name,"aacute"       ) ) code=225;
    else if( !strcmp(name,"eacute"       ) ) code=233;
    else if( !strcmp(name,"iacute"       ) ) code=237;
    else if( !strcmp(name,"oacute"       ) ) code=243;
    else if( !strcmp(name,"uacute"       ) ) code=250;
    else if( !strcmp(name,"Aacute"       ) ) code=193;
    else if( !strcmp(name,"Eacute"       ) ) code=201;
    else if( !strcmp(name,"Iacute"       ) ) code=205;
    else if( !strcmp(name,"Oacute"       ) ) code=211;
    else if( !strcmp(name,"Uacute"       ) ) code=218;
    else if( !strcmp(name,"adiaeresis"   ) ) code=228;
    else if( !strcmp(name,"odiaeresis"   ) ) code=246;
    else if( !strcmp(name,"udiaeresis"   ) ) code=252;
    else if( !strcmp(name,"Adiaeresis"   ) ) code=196;
    else if( !strcmp(name,"Odiaeresis"   ) ) code=214;
    else if( !strcmp(name,"Udiaeresis"   ) ) code=220;
    else if( !strcmp(name,"odoubleacute" ) ) code=337;
    else if( !strcmp(name,"udoubleacute" ) ) code=369;
    else if( !strcmp(name,"Odoubleacute" ) ) code=336;
    else if( !strcmp(name,"Udoubleacute" ) ) code=368;

    if( code )
    {
        // már megvan
    }

    else if( !strcmp(name,"KP_Decimal") ) // KP_DEL+NumLock
    {
        //printf("(Del)");
        code='.'; // magyarban esetleg ','
    }

    else if( !strcmp(name,"Delete") )  // NAV_DEL
    {
        //printf("(Del)");
        code=keycode_gtk(keyval,state);
    }

    else if( !strcmp(name,"KP_Delete") ) // KP_DEL
    {
        //printf("(Del)");
        code=keycode_gtk(keyval,state);
    }


    else if( unicode==0 || unicode==13 ) // Fun-key+Navig
    {
        //printf("(Fun)");
        code=keycode_gtk(keyval,state);
    }

    else if( (state&2) && 'a'<=unicode  && unicode<='z' )
    {
        //printf("(Ctl)");
        code=(unicode-'a'+1); //CTRL_A,...,CTRL_Z
    }

    else if( (state&4) && 'a'<=unicode  && unicode<='z' )
    {
        //printf("(Alt)");
        code=-(unicode-'a'+1); //ALT_A,...,ALT_Z
    }
    else
    {
        //printf("(Uni)");
        code=unicode;
    }

#ifdef NOTDEFINED
    printf(" ");
    printf("KEYVAL:0x%x  ",keyval);
    printf("STATE:%d  ",state);
    printf("NAME:%s  ",name);
    printf("UNICODE:%d  ",unicode);
    printf("inkey=%d",code);

    if( unicode>=32 )
    {
        char utf8[32]={0};
        ucs_to_utf8(unicode,utf8);
        printf(" [%s]",utf8);
    }
    printf("\n");
#endif

    if( code==22 && (state&7)==2 ) // CTRL-v (paste)
    {
        GtkWidget *widget=GTK_WIDGET(gtkwindow);
        GdkDisplay *display=gtk_widget_get_display(widget);
        GdkClipboard *clipboard=gdk_display_get_clipboard(display);
        gdk_clipboard_read_text_async(clipboard,NULL,cb_clipboard,user_data);
    }
    else if( code )
    {
        tcpio_sendkey(code);
    }

    return FALSE;  // az esemény kezelve van, nincs további feldolgozás
    //return TRUE;   // az esemény továbbadódhat más kezelőknek
}

//----------------------------------------------------------------------------------------
static void cb_key_released(
        GtkEventControllerKey *controller,
        guint keyval,
        guint keycode,
        GdkModifierType state,
        gpointer user_data)
{
    // empty
}

//----------------------------------------------------------------------------------------
static void cb_destroy()
{
    //printf("DESTROY\n");
}

//----------------------------------------------------------------------------------------
static void cb_focus_enter( GtkEventControllerFocus *controller, gpointer user_data)
{
    //printf("FOCUS-ENTER\n");
    cursor_focus=1;
}

//----------------------------------------------------------------------------------------
static void cb_focus_leave( GtkEventControllerFocus *controller, gpointer user_data)
{
    //printf("FOCUS-LEAVE\n");
    cursor_focus=0;
}


//----------------------------------------------------------------------------
static int cb_timeout(void*view)
{
    //printf("cb_timeout %p\n",view);

    if( dirty_size ) //ennek kell elol lenni!
    {
        setwsize_gtk(GTK_WIDGET(view));
    }
    else if( dirty_buffer )
    {
        invalidate_gtk();
    }
    else if( dirty_caption )
    {
        setcaption_gtk();
    }
    else if( dirty_curpos )
    {
        setcursor_gtk();
    }

    unsigned tick=gettickcount()-cursor_tick;

    if( cursor_state && tick>400  )
    {
        //printf("blink0\n");
        blink(0);
    }
    else if( cursor_onoff && cursor_focus && !cursor_state && tick>200  )
    {
        //printf("blink1\n");
        blink(1);
    }
    return 1;
}


//----------------------------------------------------------------------------------------
static void cb_map(GtkWidget *widget, gpointer data)
{
    // kiirja egy widget adatit
    printf("MAP1--------------\n");
    printf("widget:%p name=%s type=%s\n", (void*)widget, gtk_widget_get_name(widget),G_OBJECT_TYPE_NAME(widget));
    int min, nat;
    int min_baseline, nat_baseline;
    gtk_widget_measure(widget,GTK_ORIENTATION_HORIZONTAL,-1,&min,&nat,&min_baseline,&nat_baseline);
    printf("HORIZONTAL: min=%d nat=%d\n", min, nat);
    gtk_widget_measure(widget,GTK_ORIENTATION_VERTICAL,  -1,&min,&nat,&min_baseline,&nat_baseline);
    printf("VERTICAL  : min=%d nat=%d\n", min, nat);
    printf("MAP2--------------\n");
}


//----------------------------------------------------------------------------------------
static void activate(GtkApplication *app, gpointer user_data)
{
    set_font();

    gtkwindow = gtk_application_window_new(app);               //gtk_widget_set_name(gtkwindow,"term-window"); printf("%p\n",gtkwindow);
    gtk_window_set_title(GTK_WINDOW(gtkwindow),"terminal-gtk4");
    //gtk_window_set_default_size(GTK_WINDOW(gtkwindow),1200,600);
    gtk_window_set_resizable(GTK_WINDOW(gtkwindow),0);
    g_signal_connect(GTK_WIDGET(gtkwindow),"destroy",G_CALLBACK(cb_destroy),NULL);

    GtkWidget *vbox=gtk_box_new(GTK_ORIENTATION_VERTICAL,0);   //gtk_widget_set_name(vbox,"term-vbox");      ; printf("%p\n",vbox);
    gtk_window_set_child(GTK_WINDOW(gtkwindow),vbox);

    GtkWidget *view=gtk_text_view_new();                       //gtk_widget_set_name(view,"term-view");      ; printf("%p\n",view);
    gtk_box_append(GTK_BOX(vbox),view);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view),FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view),FALSE);
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view),GTK_WRAP_NONE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view),TRUE);
    //g_signal_connect(view,"map",G_CALLBACK(cb_map),NULL);
    gtkbuffer=gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));


  // GtkWidget *label=gtk_label_new("MMMMMMMMMM");             //gtk_widget_set_name(label,"term-label");    ; printf("%p\n",label);
  // gtk_box_append(GTK_BOX(vbox),label);
  // g_signal_connect(label,"map",G_CALLBACK(cb_map), NULL);

    // eseményvezérlők létrehozása
    // eseménykezelők csatlakoztatása
    // vezérlő hozzárendelése az ablakhoz

    GtkEventController *controller;

    controller = gtk_event_controller_key_new();
    gtk_widget_add_controller(gtkwindow, controller);
    gtk_event_controller_set_propagation_phase(controller,GTK_PHASE_CAPTURE);
        g_signal_connect(controller,"key-pressed",G_CALLBACK(cb_key_pressed),NULL);
        g_signal_connect(controller,"key-released",G_CALLBACK(cb_key_released),NULL);

    controller = gtk_event_controller_focus_new();
    gtk_widget_add_controller(GTK_WIDGET(gtkwindow), controller);
    gtk_event_controller_set_propagation_phase(controller,GTK_PHASE_CAPTURE);
        g_signal_connect(controller,"enter",G_CALLBACK(cb_focus_enter),NULL);
        g_signal_connect(controller,"leave",G_CALLBACK(cb_focus_leave),NULL);

    setwsize_gtk(view); // screenbuffer feltöltése (méretezés)

    set_icon();

    #ifdef _UNIX_
      pthread_t t=0;
      pthread_create(&t,0,tcpio_thread,0);
    #else
      DWORD threadid=0;
      CreateThread(0,0,(LPTHREAD_START_ROUTINE)tcpio_thread,0,0,&threadid);
    #endif
    sleep(100);

    g_timeout_add(10,cb_timeout,view);

    gtk_window_present(GTK_WINDOW(gtkwindow));
}

//----------------------------------------------------------------------------------------
int main(int argc, char **argv)
{
    xsigset_handlers();

    if( argc>=2 )
    {
        host=strdup(argv[1]);
    }
    if( argc>=3 )
    {
        sscanf(argv[2],"%d",&port);
    }
    //printf("HOST:[%s] PORT:[%d]\n",host,port);fflush(0);
    tcpio_ini(host,port);

    GtkApplication *app=gtk_application_new("hu.comfirm.terminal-gtk4",G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app,"activate",G_CALLBACK(activate),NULL);
    int status = g_application_run(G_APPLICATION(app),0,NULL); // argc:0, argv:NULL nincsenek atadva
    g_object_unref(app);
    return status;
}

//----------------------------------------------------------------------------------------

