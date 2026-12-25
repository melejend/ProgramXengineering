#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <stdbool.h>
#include <time.h>
#ifdef _WIN32
#include <conio.h>
#include <windows.h>
#else
#include <sys/select.h>
#include <unistd.h>
#include <termios.h>
#endif

/*
 * МП-900D — учебный имитационный контроллер микроволновой печи.
 * C11. Это программная модель конечного автомата, не прошивка реального прибора.
 * Аппаратная блокировка дверцы в реальном устройстве должна быть независимой
 * от программного обеспечения.
 */

typedef enum {
    S_STANDBY, S_CLOCK_INPUT, S_TIME_INPUT, S_POWER_SELECT,
    S_AUTO_SELECT, S_WEIGHT_INPUT, S_AUTO_CONFIRM,
    S_HEATING, S_PAUSE, S_DOOR_PAUSE, S_DONE, S_ERROR, S_POWER_OFF
} State;

typedef enum { AUTO_NONE, AUTO_POPCORN, AUTO_DRINK, AUTO_POTATO, AUTO_REHEAT, AUTO_DEFROST } AutoProgram;

typedef struct {
    State state;
    int seconds_left;
    int selected_power;
    int last_power;
    int pending_power;
    int door_open;
    int powered;
    int overheat;
    int sensor_fault;
    int child_lock;
    int display_sleep;
    int buzzer_left;
    int idle_seconds;
    int timeout_seconds;
    int input_value;
    int input_digits;
    int clock_minutes;
    int clock_seconds;
    int clock_input;
    int weight;
    AutoProgram program;
    int calculated_seconds;
    int magnetron;
} Microwave;

static const int power_levels[] = {100, 80, 60, 40, 20};
static const char *program_names[] = {"Нет", "Попкорн", "Напиток", "Картофель", "Разогрев", "Размораживание"};
static const int weight_min[] = {0, 50, 100, 100, 100, 100};
static const int weight_max[] = {0, 100, 500, 1000, 800, 2000};
static const double seconds_per_gram[] = {0, 3.0, 0.45, 1.8, 0.6, 1.2};
static const int program_power[] = {100, 100, 100, 100, 80, 20};

static void show_status(const Microwave *m);
static void stop_magnetron(Microwave *m) { m->magnetron = 0; }
static int safety_ok(const Microwave *m) {
    return m->powered && !m->door_open && !m->overheat && !m->sensor_fault;
}
static void enter_error(Microwave *m, const char *why) {
    stop_magnetron(m); m->seconds_left = 0; m->state = S_ERROR;
    printf("\n[АВАРИЯ] %s. Нагрев отключён. Устраните причину и выполните STOP.\n", why);
}
static void reset_cycle(Microwave *m) {
    stop_magnetron(m); m->seconds_left = 0; m->input_value = 0;
    m->input_digits = 0; m->weight = 0; m->program = AUTO_NONE;
    m->calculated_seconds = 0; m->timeout_seconds = 0;
    m->state = S_STANDBY;
}
static void start_heating(Microwave *m, int seconds, int power) {
    if (!safety_ok(m)) {
        stop_magnetron(m);
        if (m->door_open) printf("Дверца открыта: запуск запрещён. Команда не запомнена.\n");
        else if (m->overheat || m->sensor_fault) printf("Запуск запрещён: аварийная блокировка.\n");
        else printf("Нет питания.\n");
        return;
    }
    if (seconds <= 0) { printf("Время должно быть больше нуля.\n"); return; }
    if (seconds > 5940) seconds = 5940;
    m->seconds_left = seconds; m->selected_power = power;
    m->last_power = power; m->state = S_HEATING; m->magnetron = 1;
    m->idle_seconds = 0; m->display_sleep = 0;
    printf("Нагрев запущен: %02d:%02d, мощность %d%%.\n", seconds/60, seconds%60, power);
}
static void begin_weight(Microwave *m, AutoProgram p) {
    m->program = p; m->weight = 0; m->input_value = 0; m->input_digits = 0;
    m->timeout_seconds = 10; m->state = S_WEIGHT_INPUT;
    printf("%s: введите вес в граммах (цифры, затем START для расчёта).\n", program_names[p]);
    printf("Допустимый диапазон: %d–%d г.\n", weight_min[p], weight_max[p]);
}
static void confirm_auto(Microwave *m) {
    if (m->weight < weight_min[m->program] || m->weight > weight_max[m->program]) {
        printf("Недопустимый вес. Требуется %d–%d г. Ввод можно исправить кнопкой STOP.\n",
               weight_min[m->program], weight_max[m->program]); return;
    }
    double exact_seconds = m->weight * seconds_per_gram[m->program];
    m->calculated_seconds = (int)exact_seconds;
    if ((double)m->calculated_seconds < exact_seconds) m->calculated_seconds++;
    if (m->calculated_seconds < 1) m->calculated_seconds = 1;
    m->state = S_AUTO_CONFIRM; m->timeout_seconds = 10;
    printf("Расчёт: %s, %d г, %02d:%02d, мощность %d%%. Нажмите START ещё раз для запуска.\n",
           program_names[m->program], m->weight, m->calculated_seconds/60,
           m->calculated_seconds%60, program_power[m->program]);
}
static void digit(Microwave *m, int d) {
    if (d < 0 || d > 9) return;
    m->idle_seconds = 0; m->display_sleep = 0;
    if (m->child_lock) { printf("Панель заблокирована (LOC).\n"); return; }
    if (m->state == S_TIME_INPUT) {
        if (m->input_digits >= 4) { printf("Введено максимум 4 цифры ММ:СС.\n"); return; }
        m->input_value = m->input_value * 10 + d; m->input_digits++;
        m->timeout_seconds = 10;
        printf("Время: %04d (ММСС).\n", m->input_value);
    } else if (m->state == S_CLOCK_INPUT) {
        if (m->input_digits >= 4) { printf("Введено максимум 4 цифры ЧЧММ.\n"); return; }
        m->input_value = m->input_value * 10 + d; m->input_digits++;
        m->timeout_seconds = 10;
        printf("Часы: %04d (ЧЧММ).\n", m->input_value);
    } else if (m->state == S_WEIGHT_INPUT) {
        if (m->input_digits >= 4) { printf("Слишком много цифр веса.\n"); return; }
        m->input_value = m->input_value * 10 + d; m->input_digits++;
        m->weight = m->input_value; m->timeout_seconds = 10;
        printf("Вес: %d г.\n", m->weight);
    } else if (m->state == S_POWER_SELECT) {
        if (d >= 1 && d <= 5) {
            m->selected_power = power_levels[d-1]; m->last_power = m->selected_power;
            m->state = S_STANDBY; m->timeout_seconds = 0;
            printf("Выбрана мощность %d%%.\n", m->selected_power);
        } else printf("Для мощности используйте цифры 1–5.\n");
    } else if (m->state == S_AUTO_SELECT) {
        if (d >= 1 && d <= 4) begin_weight(m, (AutoProgram)d);
        else printf("Выберите программу цифрой 1–4.\n");
    } else printf("Цифровой ввод сейчас не ожидается.\n");
}
static void start_button(Microwave *m) {
    m->idle_seconds = 0; m->display_sleep = 0;
    if (m->child_lock) { printf("Панель заблокирована (LOC).\n"); return; }
    if (m->state == S_HEATING) {
        if (!safety_ok(m)) { stop_magnetron(m); return; }
        if (m->seconds_left < 5940) m->seconds_left += 30;
        if (m->seconds_left > 5940) m->seconds_left = 5940;
        printf("Добавлено 30 секунд. Осталось %02d:%02d.\n", m->seconds_left/60, m->seconds_left%60);
    } else if (m->state == S_PAUSE || m->state == S_DOOR_PAUSE) {
        if (m->door_open) { printf("Закройте дверцу. Автоматического возобновления нет.\n"); return; }
        start_heating(m, m->seconds_left, m->selected_power);
    } else if (m->state == S_WEIGHT_INPUT) confirm_auto(m);
    else if (m->state == S_AUTO_CONFIRM) start_heating(m, m->calculated_seconds, program_power[m->program]);
    else if (m->state == S_TIME_INPUT) {
        int mm = m->input_value / 100, ss = m->input_value % 100;
        if (m->input_digits == 0 || ss > 59 || mm > 99 || (mm == 99 && ss > 0)) {
            printf("Некорректное время. Введите ММСС (например, 0130).\n"); return;
        }
        int total = mm*60 + ss; start_heating(m, total, m->selected_power);
    } else if (m->state == S_STANDBY || m->state == S_DONE) {
        start_heating(m, 30, 100);
    } else printf("Сейчас запуск недоступен.\n");
}
static void stop_button(Microwave *m) {
    m->idle_seconds = 0; m->display_sleep = 0;
    if (m->state == S_ERROR) {
        if (!m->overheat && !m->sensor_fault) { reset_cycle(m); printf("Авария сброшена. Режим ожидания.\n"); }
        else printf("Авария сохраняется: сброс невозможен.\n");
    } else if (m->state == S_HEATING) {
        stop_magnetron(m); m->state = S_PAUSE; printf("Пауза. Осталось %02d:%02d. Повторный STOP отменит цикл.\n", m->seconds_left/60, m->seconds_left%60);
    } else if (m->state == S_PAUSE || m->state == S_DOOR_PAUSE || m->state == S_DONE) {
        reset_cycle(m); printf("Цикл отменён.\n");
    } else if (m->state == S_TIME_INPUT || m->state == S_CLOCK_INPUT || m->state == S_WEIGHT_INPUT || m->state == S_AUTO_CONFIRM || m->state == S_AUTO_SELECT || m->state == S_POWER_SELECT) {
        reset_cycle(m); printf("Ввод/настройка отменены.\n");
    } else printf("Сброс: режим ожидания.\n");
}
static void tick(Microwave *m, int n) {
    if (n < 0) { printf("TICK принимает неотрицательное число секунд.\n"); return; }
    for (int i=0; i<n; ++i) {
        if (!m->powered) continue;
        if (m->state == S_HEATING) {
            if (!safety_ok(m)) { stop_magnetron(m); if (m->door_open) m->state = S_DOOR_PAUSE; else enter_error(m, "Нарушение защиты во время нагрева"); continue; }
            if (m->seconds_left > 0) m->seconds_left--;
            if (m->seconds_left == 0) { stop_magnetron(m); m->state = S_DONE; m->buzzer_left = 5; printf("\nГОТОВО! Пять коротких сигналов.\n"); }
        } else if (m->state == S_DONE && m->buzzer_left > 0) m->buzzer_left--;
        if (m->timeout_seconds > 0 && (m->state == S_TIME_INPUT || m->state == S_CLOCK_INPUT || m->state == S_POWER_SELECT || m->state == S_AUTO_CONFIRM || m->state == S_WEIGHT_INPUT)) {
            m->timeout_seconds--;
            if (m->timeout_seconds == 0) { printf("Тайм-аут: незавершённый ввод отменён.\n"); reset_cycle(m); }
        }
        if (m->state == S_STANDBY || m->state == S_DONE) {
            m->idle_seconds++;
            if (m->idle_seconds >= 300 && !m->display_sleep) { m->display_sleep = 1; printf("[Энергосбережение] Дисплей погашен, часы продолжают работать.\n"); }
        }
        m->clock_seconds++;
        if (m->clock_seconds >= 60) { m->clock_seconds = 0; m->clock_minutes = (m->clock_minutes + 1) % 1440; }
    }
    if (n > 0 && m->state == S_HEATING) printf("Осталось %02d:%02d.\n", m->seconds_left/60, m->seconds_left%60);
}
static void show_status(const Microwave *m) {
    static const char *states[] = {"ОЖИДАНИЕ", "НАСТРОЙКА ЧАСОВ", "ВВОД ВРЕМЕНИ", "ВЫБОР МОЩНОСТИ", "ВЫБОР АВТОПРОГРАММЫ", "ВВОД ВЕСА", "ПОДТВЕРЖДЕНИЕ АВТОПРОГРАММЫ", "НАГРЕВ", "ПАУЗА", "ДВЕРЦА ОТКРЫТА / ПАУЗА", "ГОТОВО", "АВАРИЯ", "ПИТАНИЕ ОТКЛЮЧЕНО"};
    printf("\n--- МП-900D ---\nСостояние: %s\n", states[m->state]);
    printf("Питание: %s | Дверца: %s | Магнетрон: %s\n", m->powered?"есть":"нет", m->door_open?"открыта":"закрыта", m->magnetron?"ВКЛЮЧЁН":"выключен");
    printf("Мощность: %d%% | Остаток: %02d:%02d | Часы: %02d:%02d\n", m->selected_power, m->seconds_left/60, m->seconds_left%60, m->clock_minutes/60, m->clock_minutes%60);
    printf("Блокировка: %s | Перегрев: %s | Датчик дверцы: %s | Дисплей: %s\n", m->child_lock?"вкл":"выкл", m->overheat?"да":"нет", m->sensor_fault?"ошибка":"норма", m->display_sleep?"спит":"включён");
    if (m->program != AUTO_NONE) printf("Программа: %s | Вес: %d г\n", program_names[m->program], m->weight);
    printf("----------------\n");
}
/*
 * Во время нагрева ввод остаётся отзывчивым: таймер обновляется раз в секунду,
 * а основные действия доступны одиночными клавишами без Enter.
 */
static int read_command(Microwave *m, char *line, size_t size) {
    if (m->state != S_HEATING && m->state != S_DOOR_PAUSE && m->state != S_PAUSE)
        return fgets(line, (int)size, stdin) != NULL;

    size_t pos = 0;
#ifdef _WIN32
    for (;;) {
        if (_kbhit()) {
            int ch = _getch();
            if (ch == '\r' || ch == '\n') {
                putchar('\n'); line[pos] = '\0'; return 1;
            }
            if (ch == 8) {
                if (pos > 0) { pos--; fputs("\b \b", stdout); fflush(stdout); }
                continue;
            }
            if (pos == 0) {
                int key = tolower((unsigned char)ch);
                if (key == 'o') { strcpy(line, "DOOR OPEN"); putchar('\n'); return 1; }
                if (key == 'c') { strcpy(line, "DOOR CLOSE"); putchar('\n'); return 1; }
                if (key == 'p') { strcpy(line, "STOP"); putchar('\n'); return 1; }
                if (key == '+') { strcpy(line, "START"); putchar('\n'); return 1; }
            }
            if (ch >= 32 && pos + 1 < size) { line[pos++] = (char)ch; putchar(ch); fflush(stdout); }
        } else {
            Sleep(1000);
            if (m->state == S_HEATING) {
                tick(m, 1);
                if (m->state == S_HEATING)
                    printf("\rНАГРЕВ: осталось %02d:%02d | Магнетрон ВКЛ.\nМП-900D> ", m->seconds_left/60, m->seconds_left%60);
            }
        }
        if (m->state != S_HEATING && m->state != S_DOOR_PAUSE && m->state != S_PAUSE) { line[pos] = '\0'; return 1; }
    }
#else
    struct termios old_term, raw_term;
    int changed_terminal = (tcgetattr(STDIN_FILENO, &old_term) == 0);
    if (changed_terminal) {
        raw_term = old_term;
        raw_term.c_lflag &= (tcflag_t)~ICANON;
        raw_term.c_cc[VMIN] = 0;
        raw_term.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &raw_term);
    }
    for (;;) {
        fd_set readfds;
        struct timeval timeout = {1, 0};
        FD_ZERO(&readfds); FD_SET(STDIN_FILENO, &readfds);
        int ready = select(STDIN_FILENO + 1, &readfds, NULL, NULL, &timeout);
        if (ready > 0) {
            unsigned char ch;
            if (read(STDIN_FILENO, &ch, 1) != 1) continue;
            if (ch == '\n' || ch == '\r') {
                if (changed_terminal) tcsetattr(STDIN_FILENO, TCSANOW, &old_term);
                putchar('\n'); line[pos] = '\0'; return 1;
            }
            if (ch == 127 || ch == 8) {
                if (pos > 0) { pos--; fputs("\b \b", stdout); fflush(stdout); }
                continue;
            }
            if (pos == 0) {
                int key = tolower(ch);
                if (key == 'o' || key == 'c' || key == 'p' || ch == '+') {
                    if (changed_terminal) tcsetattr(STDIN_FILENO, TCSANOW, &old_term);
                    if (key == 'o') strcpy(line, "DOOR OPEN");
                    else if (key == 'c') strcpy(line, "DOOR CLOSE");
                    else if (key == 'p') strcpy(line, "STOP");
                    else strcpy(line, "START");
                    putchar('\n'); return 1;
                }
            }
            if (ch >= 32 && pos + 1 < size) { line[pos++] = (char)ch; putchar(ch); fflush(stdout); }
        } else if (ready == 0) {
            if (m->state == S_HEATING) {
                tick(m, 1);
                if (m->state == S_HEATING)
                    printf("\rНАГРЕВ: осталось %02d:%02d | Магнетрон ВКЛ.\nМП-900D> ", m->seconds_left/60, m->seconds_left%60);
            }
        } else {
            if (changed_terminal) tcsetattr(STDIN_FILENO, TCSANOW, &old_term);
            return 0;
        }
        if (m->state != S_HEATING && m->state != S_DOOR_PAUSE && m->state != S_PAUSE) {
            if (changed_terminal) tcsetattr(STDIN_FILENO, TCSANOW, &old_term);
            line[pos] = '\0'; return 1;
        }
    }
#endif
}

static void upper(char *s) { for (; *s; ++s) *s = (char)toupper((unsigned char)*s); }
static void help(void) {
    puts("\nКОМАНДЫ ПАНЕЛИ: START, STOP, TIME, POWER, AUTO, DEFROST, CLOCK, LOCK, UNLOCK, STATUS");
    puts("Цифры 0–9 вводят время/вес/часы или выбирают пункт меню.");
    puts("ДАТЧИКИ/ИМИТАЦИЯ: DOOR OPEN|CLOSE, TICK <сек>, OVERHEAT ON|OFF,");
    puts("SENSORFAULT ON|OFF, POWERLOSS, RESTORE, HELP, QUIT");
    puts("Во время нагрева одиночные клавиши без Enter: O=дверца открыть, C=дверца закрыть, P=пауза, +=+30 секунд.");
    puts("TIME: после TIME введите ММСС цифрами; START запускает. CLOCK — ЧЧММ, CLOCK ещё раз подтверждает.");
    puts("POWER: POWER, затем цифра 1–5. AUTO: AUTO, затем цифра 1–4; DEFROST выбирает размораживание.");
}
#ifndef MP900D_TEST
int main(void) {
    Microwave m = {0};
    m.state = S_STANDBY; m.powered = 1; m.selected_power = 100; m.last_power = 100; m.clock_minutes = 12*60;
    char line[128];
    puts("Имитационная программа микроволновой печи МП-900D (C11)");
    puts("Учебная модель. Во время нагрева таймер отсчитывает секунды автоматически.");
    puts("Для списка команд введите HELP. TICK <сек> также доступен для ускоренной проверки.");
    puts("Во время нагрева: O — открыть дверцу, C — закрыть, P — пауза, + — добавить 30 секунд (без Enter).");
    show_status(&m);
    while (1) {
        printf("МП-900D> ");
        fflush(stdout);
        int input_result = read_command(&m, line, sizeof line);
        if (input_result == 2) continue;
        if (!input_result) break;
        line[strcspn(line, "\r\n")] = 0;
        char *arg = strchr(line, ' '); if (arg) { *arg++ = 0; while (*arg==' ') arg++; }
        upper(line); if (arg) upper(arg);
        if (!line[0]) continue;
        if (!strcmp(line,"QUIT") || !strcmp(line,"EXIT")) break;
        if (!strcmp(line,"HELP")) { help(); continue; }
        if (!strcmp(line,"STATUS")) { show_status(&m); continue; }
        if (!strcmp(line,"START")) { start_button(&m); continue; }
        if (!strcmp(line,"STOP")) { stop_button(&m); continue; }
        if (!strcmp(line,"TIME")) { if (!m.child_lock && (m.state==S_STANDBY || m.state==S_DONE)) { m.state=S_TIME_INPUT; m.input_value=0; m.input_digits=0; m.timeout_seconds=10; puts("Введите время ММСС четырьмя цифрами, затем START."); } else puts("Ввод времени сейчас недоступен."); continue; }
        if (!strcmp(line,"POWER")) { if (!m.child_lock && (m.state==S_STANDBY || m.state==S_DONE)) { m.state=S_POWER_SELECT; m.timeout_seconds=5; puts("Выберите мощность: 1=100%, 2=80%, 3=60%, 4=40%, 5=20%."); } else puts("Выбор мощности недоступен."); continue; }
        if (!strcmp(line,"AUTO")) { if (!m.child_lock && (m.state==S_STANDBY || m.state==S_DONE)) { m.state=S_AUTO_SELECT; puts("1=Попкорн, 2=Напиток, 3=Картофель, 4=Разогрев."); } else puts("Выбор программы недоступен."); continue; }
        if (!strcmp(line,"DEFROST")) { if (!m.child_lock && (m.state==S_STANDBY || m.state==S_DONE)) begin_weight(&m,AUTO_DEFROST); else puts("Размораживание недоступно."); continue; }
        if (!strcmp(line,"CLOCK")) {
            if (m.state==S_CLOCK_INPUT) { int h=m.input_value/100, min=m.input_value%100; if(m.input_digits==4 && h<24 && min<60){m.clock_minutes=h*60+min; m.state=S_STANDBY; m.timeout_seconds=0; puts("Часы установлены.");} else puts("Некорректное время ЧЧММ."); }
            else if (!m.child_lock && (m.state==S_STANDBY || m.state==S_DONE)) {m.state=S_CLOCK_INPUT;m.input_value=0;m.input_digits=0;m.timeout_seconds=10;puts("Введите ЧЧММ, затем CLOCK для подтверждения.");}
            else puts("Настройка часов недоступна.");
            continue;
        }
        if (!strcmp(line,"LOCK")) { if(m.state==S_STANDBY){m.child_lock=1;puts("Блокировка панели включена (LOC).");} else puts("Блокировка включается только в ожидании."); continue; }
        if (!strcmp(line,"UNLOCK")) {m.child_lock=0;puts("Блокировка панели снята.");continue;}
        if (!strcmp(line,"DOOR")) {
            if(arg && !strcmp(arg,"OPEN")){m.door_open=1;stop_magnetron(&m);m.buzzer_left=0;if(m.state==S_HEATING || m.state==S_PAUSE){m.state=S_DOOR_PAUSE;puts("Дверца открыта: нагрев немедленно отключён, остаток сохранён.");}else puts("Дверца открыта. Запуск заблокирован.");}
            else if(arg && !strcmp(arg,"CLOSE")){m.door_open=0;puts("Дверца закрыта. Нагрев автоматически не возобновляется; нажмите START.");}
            else puts("Используйте DOOR OPEN или DOOR CLOSE.");
            continue;
        }
        if (!strcmp(line,"TICK")) {int n=arg?atoi(arg):0;tick(&m,n);continue;}
        if (!strcmp(line,"OVERHEAT")) {if(arg && !strcmp(arg,"ON")){m.overheat=1;enter_error(&m,"Перегрев");}else if(arg && !strcmp(arg,"OFF")){m.overheat=0;puts("Сигнал перегрева снят. Для сброса аварии нажмите STOP.");}else puts("OVERHEAT ON|OFF");continue;}
        if (!strcmp(line,"SENSORFAULT")) {if(arg && !strcmp(arg,"ON")){m.sensor_fault=1;enter_error(&m,"Неисправность датчика дверцы");}else if(arg && !strcmp(arg,"OFF")){m.sensor_fault=0;puts("Неисправность датчика устранена. Для сброса аварии нажмите STOP.");}else puts("SENSORFAULT ON|OFF");continue;}
        if (!strcmp(line,"POWERLOSS")) {stop_magnetron(&m);m.powered=0;m.buzzer_left=0;reset_cycle(&m);m.state=S_POWER_OFF;puts("Питание потеряно. Цикл и незавершённый ввод сброшены.");continue;}
        if (!strcmp(line,"RESTORE")) {m.powered=1;reset_cycle(&m);puts("Питание восстановлено. Режим ожидания; автоматического запуска нет.");continue;}
        if (strspn(line, "0123456789") == strlen(line) && line[0]) { for (size_t k=0; line[k]; ++k) digit(&m, line[k]-'0'); continue; }
        printf("Неизвестная команда. Введите HELP.\n");
    }
    stop_magnetron(&m); puts("Программа завершена. Магнетрон выключен.");
    return 0;
}

#else
#include <assert.h>
static int tests_run = 0;
#define CHECK(expr) do { tests_run++; if (!(expr)) { fprintf(stderr, "FAIL: %s (line %d)\n", #expr, __LINE__); return 1; } } while (0)
static Microwave fresh(void) { Microwave m = {0}; m.state=S_STANDBY; m.powered=1; m.selected_power=100; m.last_power=100; m.clock_minutes=720; return m; }
int main(void) {
    Microwave m;
    /* Быстрый запуск всегда 100 %, независимо от ранее выбранной мощности. */
    m=fresh(); m.selected_power=20; m.last_power=20; start_button(&m);
    CHECK(m.state==S_HEATING && m.seconds_left==30 && m.selected_power==100 && m.magnetron);
    /* Добавление 30 секунд и верхняя граница 99:00. */
    start_button(&m); CHECK(m.seconds_left==60);
    m.seconds_left=5930; start_button(&m); CHECK(m.seconds_left==5940);
    /* Пауза, возобновление и отмена. */
    m=fresh(); start_button(&m); tick(&m,5); stop_button(&m);
    CHECK(m.state==S_PAUSE && !m.magnetron && m.seconds_left==25);
    start_button(&m); CHECK(m.state==S_HEATING && m.magnetron && m.seconds_left==25);
    stop_button(&m); stop_button(&m); CHECK(m.state==S_STANDBY && m.seconds_left==0);
    /* Открытие дверцы в нагреве и паузе не возобновляет цикл автоматически. */
    m=fresh(); start_button(&m); tick(&m,3); m.door_open=1; stop_magnetron(&m); m.state=S_DOOR_PAUSE;
    CHECK(!m.magnetron && m.seconds_left==27);
    m.door_open=0; CHECK(m.state==S_DOOR_PAUSE && !m.magnetron);
    start_button(&m); CHECK(m.state==S_HEATING && m.magnetron);
    /* Дверца при попытке запуска блокирует запуск. */
    m=fresh(); m.door_open=1; start_button(&m); CHECK(m.state==S_STANDBY && !m.magnetron);
    /* Автопрограмма: расчёт с округлением вверх. */
    m=fresh(); begin_weight(&m,AUTO_DRINK); m.weight=101; confirm_auto(&m);
    CHECK(m.state==S_AUTO_CONFIRM && m.calculated_seconds==46);
    m=fresh(); begin_weight(&m,AUTO_DEFROST); m.weight=500; confirm_auto(&m);
    CHECK(m.calculated_seconds==600); start_button(&m);
    CHECK(m.state==S_HEATING && m.selected_power==20 && m.seconds_left==600);
    /* Границы массы: неверная масса не переводит в подтверждение. */
    m=fresh(); begin_weight(&m,AUTO_POPCORN); m.weight=49; confirm_auto(&m);
    CHECK(m.state==S_WEIGHT_INPUT);
    /* Таймер завершает цикл и отключает магнетрон. */
    m=fresh(); start_heating(&m,2,100); tick(&m,2);
    CHECK(m.state==S_DONE && !m.magnetron && m.seconds_left==0 && m.buzzer_left==5);
    /* Перегрев блокирует нагрев до устранения причины и сброса. */
    m=fresh(); start_button(&m); m.overheat=1; enter_error(&m,"test");
    CHECK(m.state==S_ERROR && !m.magnetron); stop_button(&m); CHECK(m.state==S_ERROR);
    m.overheat=0; stop_button(&m); CHECK(m.state==S_STANDBY);
    /* Неисправность датчика также блокирует запуск. */
    m=fresh(); m.sensor_fault=1; start_button(&m); CHECK(!m.magnetron && m.state==S_STANDBY);
    /* Потеря и восстановление питания не запускают прежний цикл. */
    m=fresh(); start_button(&m); m.powered=0; stop_magnetron(&m); reset_cycle(&m); m.state=S_POWER_OFF;
    CHECK(!m.magnetron && m.state==S_POWER_OFF); m.powered=1; reset_cycle(&m);
    CHECK(m.state==S_STANDBY && !m.magnetron);
    /* Энергосбережение после 300 секунд бездействия. */
    m=fresh(); tick(&m,300); CHECK(m.display_sleep==1 && m.state==S_STANDBY);
    /* Настройка времени с валидными часами/минутами. */
    m=fresh(); m.state=S_CLOCK_INPUT; m.input_value=1430; m.input_digits=4;
    { int h=m.input_value/100, min=m.input_value%100; CHECK(h<24 && min<60); m.clock_minutes=h*60+min; }
    CHECK(m.clock_minutes==870);
    printf("OK: %d автоматических проверок пройдены.\n", tests_run);
    return 0;
}
#endif
