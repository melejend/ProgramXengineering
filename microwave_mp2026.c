/* MP-2026: console simulator of microwave control logic (C11).
 * Simulation only. No physical magnetron or safety circuit is controlled here.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdbool.h>
#include <ctype.h>

#ifdef _WIN32
#include <windows.h>
#define SLEEP_MS(x) Sleep((DWORD)(x))
#else
#include <unistd.h>
#define SLEEP_MS(x) usleep((useconds_t)((x) * 1000))
#endif

typedef enum { ST_READY, ST_SETUP, ST_HEATING, ST_DOOR_PAUSE, ST_DONE, ST_ECO, ST_ERROR, ST_RESUME } State;
typedef enum { ERR_NONE, ERR_E01, ERR_E02 } Error;

typedef struct {
    State state;
    Error error;
    int power;
    int remaining;
    int door_open;
    int resume_lock;
    int finished_lock;
    int backlight;
    int beep_left;
    int done_left;
    int idle_seconds;
    int door_seconds;
    int door_beep_seconds;
    int colon_phase;
} Microwave;

static const int powers[] = {0,100,300,500,700,900};
static const char *state_name(State s) {
    switch(s) { case ST_READY:return "ОЖИДАНИЕ"; case ST_SETUP:return "УСТАНОВКА"; case ST_HEATING:return "НАГРЕВ"; case ST_DOOR_PAUSE:return "ПАУЗА: ДВЕРЬ ОТКРЫТА"; case ST_DONE:return "ЗАВЕРШЕНИЕ"; case ST_ECO:return "ЭНЕРГОСБЕРЕЖЕНИЕ"; case ST_ERROR:return "АВАРИЯ"; case ST_RESUME:return "ВОЗОБНОВЛЕНИЕ ПИТАНИЯ"; default:return "НЕИЗВЕСТНО"; }
}
static void init(Microwave *m) { memset(m,0,sizeof(*m)); m->state=ST_READY; m->power=500; m->backlight=1; }
static int valid_power(int p) { for(size_t i=0;i<sizeof(powers)/sizeof(powers[0]);i++) if(powers[i]==p)return 1; return 0; }
static void fmt_time(int sec,char *b,size_t n) { if(sec<0)sec=0; snprintf(b,n,"%02d:%02d",sec/60,sec%60); }
static void display(const Microwave *m) {
    char t[16]; fmt_time(m->remaining,t,sizeof(t));
    printf("\n+------------------------------+\n| МИКРОВОЛНОВАЯ ПЕЧЬ МП-2026   |\n+------------------------------+\n");
    switch(m->state) {
      case ST_READY: case ST_ECO: printf("| Готов                         |\n| Мощность: %-4s Вт             |\n",m->power? (m->power==100?"100":m->power==300?"300":m->power==500?"500":m->power==700?"700":"900"):"Выкл"); break;
      case ST_SETUP: printf("| Установка                     |\n| Время: %-20s|\n",t); break;
      case ST_HEATING: printf("| Нагрев                        |\n| Осталось: %-18s|\n",t); break;
      case ST_DOOR_PAUSE: printf("| Дверь открыта                 |\n| Закройте дверцу               |\n"); break;
      case ST_DONE: printf("| Готово                        |\n| Откройте дверцу               |\n"); break;
      case ST_ERROR: printf("| Ошибка                        |\n| Код: %-22s|\n",m->error==ERR_E01?"E01 — перегрев":"E02 — датчик двери"); break;
      case ST_RESUME: printf("| Возобновите запуск            |\n| Сбросьте время в 00:00        |\n"); break;
    }
    printf("+------------------------------+\nСостояние: %s | Дверца: %s | Подсветка: %s\n",state_name(m->state),m->door_open?"ОТКРЫТА":"ЗАКРЫТА",m->backlight?"ВКЛ":"ВЫКЛ");
    printf("Мощность: %d Вт | Остаток: %s | Нагрев: %s\n",m->power,t,m->state==ST_HEATING?"ВКЛ":"ВЫКЛ");
}
/* User knob positions: minute values below 10 in 1-min increments; 10..30 in 5-min increments. */
static int normalize_minutes(int min) { if(min<0)min=0; if(min>30)min=30; if(min<=10)return min; return 10+((min-10+2)/5)*5; }
static void set_minutes(Microwave *m,int min) {
    min=normalize_minutes(min);
    if(m->resume_lock || m->finished_lock) { if(min==0){m->resume_lock=0;m->finished_lock=0;m->remaining=0;m->state=m->door_open?ST_DOOR_PAUSE:ST_READY;} return; }
    m->remaining=min*60;
    if(m->state==ST_HEATING || m->state==ST_DOOR_PAUSE) {
        if(min==0){m->remaining=0;m->state=ST_DONE;m->done_left=5;m->beep_left=3;}
        else if(m->state==ST_HEATING) { /* adjustment is immediate; no automatic stop */ }
    } else if(m->state!=ST_ERROR && m->state!=ST_RESUME) m->state=min?ST_SETUP:(m->door_open?ST_DOOR_PAUSE:ST_READY);
    m->idle_seconds=0; m->backlight=1;
}
static void set_power(Microwave *m,int p) {
    if(!valid_power(p))return;
    m->power=p; m->idle_seconds=0; m->backlight=1;
    if(m->state==ST_HEATING || m->state==ST_DOOR_PAUSE) {
        if(p==0){m->remaining=0;m->state=m->door_open?ST_DOOR_PAUSE:ST_READY;m->finished_lock=0;}
        else if(m->state==ST_DOOR_PAUSE && !m->door_open && m->remaining>0 && !m->error)m->state=ST_HEATING;
    } else if(m->state==ST_READY || m->state==ST_SETUP || m->state==ST_ECO) m->state=m->remaining?ST_SETUP:ST_READY;
}
static void door_open(Microwave *m) {
    if(m->state==ST_ERROR || m->state==ST_RESUME)return;
    m->door_open=1; m->backlight=1; m->idle_seconds=0; m->door_seconds=0; m->door_beep_seconds=0;
    if(m->state==ST_HEATING)m->state=ST_DOOR_PAUSE;
    else if(m->state!=ST_DONE)m->state=ST_DOOR_PAUSE;
}
static void door_close(Microwave *m) {
    m->door_open=0; m->door_seconds=0; m->door_beep_seconds=0;
    if(m->state==ST_DOOR_PAUSE) {
        if(m->remaining>0 && m->power>0 && !m->error && !m->resume_lock)m->state=ST_HEATING;
        else m->state=m->remaining?ST_SETUP:ST_READY;
    }
}
static void start_if_valid(Microwave *m) {
    if(m->state==ST_ERROR || m->resume_lock || m->finished_lock)return;
    if(!m->door_open && m->remaining>0 && m->power>0 && m->error==ERR_NONE) m->state=ST_HEATING;
}
static void power_loss(Microwave *m) { m->state=ST_RESUME; m->resume_lock=1; m->backlight=1; }
static void power_restore(Microwave *m) { m->state=ST_RESUME; m->resume_lock=1; m->door_open=0; }
static void fault(Microwave *m,Error e) { m->error=e; m->state=ST_ERROR; m->backlight=1; m->beep_left=5; }
static void tick(Microwave *m,int sec) {
    if(sec<0) return;
    for(int i=0;i<sec;i++) {
        if(m->beep_left>0)m->beep_left--;
        if(m->state==ST_HEATING) { if(m->remaining>0)m->remaining--; if(m->remaining==0){m->state=ST_DONE;m->done_left=5;m->beep_left=3;m->finished_lock=1;} }
        if(m->state==ST_DONE && m->done_left>0) { m->done_left--; if(m->done_left==0){m->state=ST_READY;m->remaining=0;} }
        if(m->state==ST_DOOR_PAUSE && m->door_open) { m->door_seconds++; if(m->door_seconds>=300){m->door_beep_seconds++; if(m->door_beep_seconds>=30){m->door_beep_seconds=0;printf("\a[СИГНАЛ] Закройте дверцу\n");}} }
        if((m->state==ST_READY || m->state==ST_ECO) && !m->door_open) {m->idle_seconds++;if(m->idle_seconds>=300){m->state=ST_ECO;m->backlight=0;}}
    }
}
static int run_tests(void) {
    int pass=0,total=0; Microwave m;
#define CHECK(x,msg) do{total++;if(x){pass++;printf("[OK] %s\n",msg);}else printf("[FAIL] %s\n",msg);}while(0)
    init(&m); set_power(&m,900); set_minutes(&m,2); start_if_valid(&m); CHECK(m.state==ST_HEATING,"запуск при закрытой дверце, времени и мощности");
    door_open(&m); CHECK(m.state==ST_DOOR_PAUSE && m.remaining==120,"открытие дверцы ставит нагрев на паузу без сброса времени");
    tick(&m,20); CHECK(m.remaining==120,"таймер не уменьшается при открытой дверце"); door_close(&m); CHECK(m.state==ST_HEATING,"закрытие дверцы возобновляет нагрев");
    tick(&m,120); CHECK(m.state==ST_DONE && m.remaining==0,"автоматическое завершение по таймеру"); tick(&m,5); CHECK(m.state==ST_READY,"переход в ожидание через 5 секунд");
    set_minutes(&m,0); set_minutes(&m,3); start_if_valid(&m); set_minutes(&m,0); CHECK(m.state==ST_DONE && m.beep_left==3,"досрочное завершение установкой нуля после обязательного сброса");
    init(&m);set_power(&m,700);set_minutes(&m,4);start_if_valid(&m);set_power(&m,0);CHECK(m.state==ST_READY && m.remaining==0,"отключение мощности сбрасывает цикл");
    init(&m);set_minutes(&m,5);start_if_valid(&m);power_loss(&m);power_restore(&m);start_if_valid(&m);CHECK(m.state==ST_RESUME,"после восстановления питания автозапуск запрещён");set_minutes(&m,0);CHECK(!m.resume_lock,"сброс времени снимает блокировку восстановления");
    init(&m);set_power(&m,500);set_minutes(&m,1);start_if_valid(&m);fault(&m,ERR_E01);CHECK(m.state==ST_ERROR && m.error==ERR_E01,"перегрев блокирует нагрев");
    init(&m);set_minutes(&m,1);start_if_valid(&m);door_open(&m);tick(&m,300);CHECK(m.state==ST_DOOR_PAUSE && m.door_seconds==300,"открытая дверца учитывает 5 минут");
    init(&m);tick(&m,300);CHECK(m.state==ST_ECO && !m.backlight,"энергосбережение после 5 минут ожидания");
    printf("\nРезультат тестирования: %d/%d пройдено.\n",pass,total);return pass==total?0:1;
#undef CHECK
}
static void help(void) {
    puts("\nКоманды: p — мощность; t — время; d — открыть/закрыть дверцу; s — проверить запуск; n — шаг таймера;\n        e — ошибка (E01/E02); o — отключить/восстановить питание; a — имитация ожидания 5 минут;\n        v — показать дисплей; h — помощь; q — выход.\nВвод времени — минуты (0..30); для ускоренной демонстрации используйте n и задайте число секунд.");
}
int main(int argc,char **argv) {
    if(argc>1 && strcmp(argv[1],"--test")==0)return run_tests();
    Microwave m; init(&m); char line[128];
    puts("МП-2026 — демонстрационный симулятор управления микроволновой печью (C11)");
    puts("Физический магнетрон не управляется. Для выхода введите q."); help(); display(&m);
    for(;;) {
        printf("\nМП-2026> "); if(!fgets(line,sizeof(line),stdin))break;
        char cmd=(char)tolower((unsigned char)line[0]); int v=0;
        switch(cmd) {
          case 'p': printf("Мощность (0,100,300,500,700,900): "); if(fgets(line,sizeof(line),stdin)&&sscanf(line,"%d",&v)==1){if(valid_power(v))set_power(&m,v);else puts("Недопустимая мощность.");} break;
          case 't': printf("Время в минутах (0..30): "); if(fgets(line,sizeof(line),stdin)&&sscanf(line,"%d",&v)==1){if(v>=0&&v<=30)set_minutes(&m,v);else puts("Время вне диапазона.");} break;
          case 'd': if(m.door_open){door_close(&m);puts("Дверца закрыта.");}else{door_open(&m);puts("Дверца открыта; нагрев отключён.");} break;
          case 's': start_if_valid(&m); if(m.state==ST_HEATING)puts("Нагрев запущен.");else puts("Запуск запрещён: проверьте дверцу, мощность, время и блокировки.");break;
          case 'n': printf("Сколько секунд промотать (1..1800): "); if(fgets(line,sizeof(line),stdin)&&sscanf(line,"%d",&v)==1&&v>0&&v<=1800)tick(&m,v);else puts("Некорректное число секунд.");break;
          case 'e': printf("Код ошибки (1=E01, 2=E02): ");if(fgets(line,sizeof(line),stdin)&&sscanf(line,"%d",&v)==1&&(v==1||v==2))fault(&m,v==1?ERR_E01:ERR_E02);break;
          case 'o': if(m.state==ST_RESUME){power_restore(&m);puts("Питание восстановлено; автоматический запуск заблокирован.");}else{power_loss(&m);puts("Имитировано отключение питания; состояние сохранено логически.");}break;
          case 'a': tick(&m,300);puts("Прошло 5 минут.");break;
          case 'v': break;
          case 'h': help(); break;
          case 'q': puts("Завершение демонстрации.");return 0;
          default: puts("Неизвестная команда. h — помощь.");break;
        }
        display(&m);
        if(m.beep_left>0)printf("\a[ЗВУКОВОЙ СИГНАЛ] Осталось условных секунд: %d\n",m.beep_left);
    }
    return 0;
}
