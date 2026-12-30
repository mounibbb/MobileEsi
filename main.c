/* MobilESI: interactive menu */
#include <stdlib.h>
#ifdef _WIN32
#include <direct.h>
#define makeDir(p) _mkdir(p)
#else
#include <sys/stat.h>
#define makeDir(p) mkdir(p, 0755)
#endif

#include "init_ops.h"
#include "subscriber_ops.h"
#include "communication_ops.h"
#include "station_ops.h"
#include "connection_ops.h"
#include "query_ops.h"

static Database db;

/* ---------------- input ---------------- */

static void quit(void)
{
    if (!dbClose(&db)) printf("Warning: the files were not closed properly\n");
    exit(0);
}

/* Reads a line into out (size bytes); asks again if it is too long */
static void askText(const char *prompt, char *out, size_t size)
{
    char line[256];
    for (;;) {
        printf("%s: ", prompt);
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin)) quit();      /* end of input */
        if (!strchr(line, '\n')) {
            for (int c = getchar(); c != '\n' && c != EOF; c = getchar()) { }
        }
        line[strcspn(line, "\r\n")] = '\0';
        if (strlen(line) < size) {
            strcpy(out, line);
            return;
        }
        printf("Too long (%d characters at most)\n", (int)size - 1);
    }
}

static int askInt(const char *prompt)
{
    char line[32], *end;
    for (;;) {
        askText(prompt, line, sizeof line);
        long v = strtol(line, &end, 10);
        if (end != line && *end == '\0' && v >= -1000000000L && v <= 1000000000L)
            return (int)v;
        printf("Please enter a whole number\n");
    }
}

static void askPhone(char *out) { askText("Phone number (10 digits)", out, PHONE_LEN + 1); }

static void askDate(const char *prompt, char *out)
{
    printf("(format DD-MM-YYYY HH:MM:SS)\n");
    askText(prompt, out, 20);
}

static void report(OpResult r) { printf("=> %s\n", opMessage(r)); }

/* ---------------- menus ---------------- */

static void initMenu(void)
{
    printf("\n1 Generate random data  2 List files  3 Characteristics  4 Check consistency  0 Back\n");
    switch (askInt("Choice")) {
    case 1: {
        char yes[8];
        askText("This erases the current data. Type yes to continue", yes, sizeof yes);
        if (strcmp(yes, "yes") != 0) break;
        int nSub = askInt("Number of subscribers (e.g. 200)");
        int nSta = askInt("Number of stations (e.g. 8)");
        int nCom = askInt("Number of communications (e.g. 300)");
        report(generateData(&db, nSub, nSta, nCom));
        if (!db.sub.f) {                     /* the files could not be reopened */
            printf("The files cannot be opened; stopping\n");
            exit(1);
        }
        break;
    }
    case 2: listFiles(&db); break;
    case 3: showCharacteristics(&db); break;
    case 4: printf("=> %s\n", dbCheck(&db) ? "consistent" : "INCONSISTENT"); break;
    }
}

static int askSubscriber(Subscriber *s)
{
    memset(s, 0, sizeof *s);
    askPhone(s->phoneNum);
    s->balance = askInt("Balance (DA)");
    askText("Name", s->name, sizeof s->name);
    askText("Address", s->address, sizeof s->address);
    return 1;
}

static void subscriberMenu(void)
{
    Subscriber s;
    char phone[PHONE_LEN + 1];
    printf("\n1 Add  2 Update  3 Delete  4 Search  0 Back\n");
    switch (askInt("Choice")) {
    case 1: askSubscriber(&s); report(addSubscriber(&db, &s)); break;
    case 2: askSubscriber(&s); report(modifySubscriber(&db, &s)); break;
    case 3: askPhone(phone); report(removeSubscriber(&db, phone)); break;
    case 4:
        askPhone(phone);
        dbResetIO(&db);
        if (dbSearchSubscriber(&db, phone, &s) == 1)
            printf("%s  %d DA  %s, %s\n", s.phoneNum, s.balance, s.name, s.address);
        else
            printf("=> not found\n");
        dbPrintIO(&db, "search subscriber");
        break;
    }
}

static void communicationMenu(void)
{
    char phone[PHONE_LEN + 1], date[20], status[4];
    int id, n;
    printf("\n1 Start  2 Terminate  3 Purge old  0 Back\n");
    switch (askInt("Choice")) {
    case 1: {
        askPhone(phone);
        askDate("Start", date);
        OpResult r = startCommunication(&db, phone, date, &id);
        report(r);
        if (r == OP_OK) printf("comID = %d\n", id);
        break;
    }
    case 2:
        id = askInt("comID");
        askText("Status (T terminated, D dropped)", status, sizeof status);
        askDate("End", date);
        report(stopCommunication(&db, id, status[0], date));
        break;
    case 3:
        askDate("Delete communications ended before", date);
        report(purgeOldCommunications(&db, date, &n));
        printf("%d removed\n", n);
        break;
    }
}

static void stationMenu(void)
{
    Station s;
    printf("\n1 Add  2 Update  3 Delete  0 Back\n");
    int choice = askInt("Choice");
    if (choice == 1 || choice == 2) {
        s.stID = askInt("Station ID");
        s.x = askInt("x");
        s.y = askInt("y");
        s.coverageRadius = askInt("Coverage radius");
        s.maxcapacity = askInt("Maximum capacity");
        report(choice == 1 ? addStation(&db, &s) : modifyStation(&db, &s));
    } else if (choice == 3) {
        report(removeStation(&db, askInt("Station ID")));
    }
}

static void connectionMenu(void)
{
    char phone[PHONE_LEN + 1], date[20];
    int n;
    printf("\n1 Add  2 Purge old (inactive devices)  0 Back\n");
    switch (askInt("Choice")) {
    case 1: {
        askPhone(phone);
        askDate("Timestamp", date);
        int x = askInt("x"), y = askInt("y");
        report(addConnection(&db, date, phone, x, y, askInt("Station ID")));
        break;
    }
    case 2:
        askDate("Delete connections older than", date);
        report(purgeOldConnections(&db, date, &n));
        printf("%d removed\n", n);
        break;
    }
}

static void queryMenu(void)
{
    char name[NAME_LEN + 1], phone[PHONE_LEN + 1], t1[20], t2[20];
    int result = 0;
    printf("\n1 History by name       2 Congested stations    3 Failures in a period\n"
           "4 Farthest devices      5 Handover targets      0 Back\n");
    switch (askInt("Query")) {
    case 1: askText("Name", name, sizeof name); result = queryHistory(&db, name); break;
    case 2: result = queryCongested(&db); break;
    case 3:
        askDate("From", t1);
        askDate("To", t2);
        result = queryFailures(&db, t1, t2);
        break;
    case 4: {
        int stID = askInt("Station ID");
        result = queryFarthest(&db, stID, askInt("How many devices"));
        break;
    }
    case 5: askPhone(phone); result = queryHandover(&db, phone); break;
    }
    if (result < 0) printf("=> invalid data or file error\n");
}

int main(void)
{
    makeDir("data");                                /* ignored if it exists */
    if (!dbOpen(&db, "data")) {
        fprintf(stderr, "Cannot open the files in the data folder\n");
        return 1;
    }
    for (;;) {
        printf("\n===== MobilESI =====\n"
               "1 Initialization and files\n2 Subscribers\n3 Communications\n"
               "4 Stations\n5 Connections\n6 Queries\n0 Exit\n");
        switch (askInt("Choice")) {
        case 1: initMenu(); break;
        case 2: subscriberMenu(); break;
        case 3: communicationMenu(); break;
        case 4: stationMenu(); break;
        case 5: connectionMenu(); break;
        case 6: queryMenu(); break;
        case 0: quit(); break;
        default: printf("Unknown choice\n");
        }
    }
}
