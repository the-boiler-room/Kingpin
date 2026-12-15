/*
 * balance_test.c: Offline unit tests for KPX historical + last-round skill auto-balancer
 */
#include "kpx_balance.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fails = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, (msg)); \
        g_fails++; \
    } \
} while (0)

static void test_name_normalization_and_bots (void)
{
    char buf[KPX_BAL_KEY_LEN];

    KPX_Bal_NormalizeName("  Player One!  ", buf, sizeof(buf));
    CHECK(strcmp(buf, "player_one!") == 0, "normalize lowercases and collapses spaces");

    KPX_Bal_NormalizeName("Bad#Name;\"\\Test", buf, sizeof(buf));
    CHECK(strcmp(buf, "badnametest") == 0, "normalize strips unsafe delimiters");

    CHECK(KPX_Bal_IsBotName("+TainT") == 1, "+ prefix detected as bot");
    CHECK(KPX_Bal_IsBotName("RegularPlayer") == 0, "human name not detected as bot");
}

static void test_ema_and_persistence (void)
{
    kpx_bal_store_t st, st2;
    const char *path = "build-opt\\balancetest\\test_kpx_balance.dat";
    const kpx_bal_record_t *rec;
    float r_ace, r_low, r_rookie_eff, r_vet_eff;
    int i;

    KPX_Bal_Init(&st, path);

    /* Strong Crash performance drives rating upward */
    for (i = 0; i < 6; i++)
    {
        float p = KPX_Bal_ComputePerfCrash(3, 0, 1, 1);
        KPX_Bal_RecordPerformance(&st, 0, "Ace", 0, p, 3, 0, 1, 1, 1700000000LL + i);
    }
    /* Weak performance drives rating downward */
    for (i = 0; i < 6; i++)
    {
        float p = KPX_Bal_ComputePerfCrash(0, 1, 0, -1);
        KPX_Bal_RecordPerformance(&st, 1, "Newbie", 0, p, 0, 1, 0, -1, 1700000000LL + i);
    }

    rec = KPX_Bal_FindRecord(&st, "ace");
    CHECK(rec != NULL && rec->rounds == 6 && rec->wins == 6, "Ace record tracked");
    r_ace = rec ? rec->ema_rating : 0.0f;
    rec = KPX_Bal_FindRecord(&st, "NEWBIE");
    CHECK(rec != NULL && rec->rounds == 6 && rec->losses == 6, "Newbie record tracked case-insensitively");
    r_low = rec ? rec->ema_rating : 0.0f;
    CHECK(r_ace > 1350.0f && r_low < 900.0f, "EMA separates strong vs weak players");

    /* Last-round performance blends with historical EMA */
    /* Veteran (6 rounds) has a bad round -> dips modestly; rookie (1 round) leans strongly on last round */
    KPX_Bal_RecordPerformance(&st, 0, "Ace", 0, 800.0f, 0, 1, 0, -1, 1700000100LL);
    r_vet_eff = KPX_Bal_GetEffectiveRating(&st, 0, "Ace");
    CHECK(r_vet_eff < r_ace && r_vet_eff > 1050.0f, "veteran blends 65% history + 35% last round");

    KPX_Bal_RecordPerformance(&st, 2, "Rookie", 0, 1500.0f, 3, 0, 1, 1, 1700000100LL);
    r_rookie_eff = KPX_Bal_GetEffectiveRating(&st, 2, "Rookie");
    CHECK(r_rookie_eff > 1380.0f, "rookie leans strongly on last-round performance");

    /* Save and reload round-trip */
    CHECK(KPX_Bal_Save(&st) == 1, "save kpx_balance.dat succeeds");
    KPX_Bal_Init(&st2, path);
    CHECK(KPX_Bal_Load(&st2, path) == 1, "load kpx_balance.dat succeeds");
    CHECK(st2.count == st.count, "record count matches after reload");
    rec = KPX_Bal_FindRecord(&st2, "Ace");
    CHECK(rec != NULL && rec->rounds == 7 && fabsf(rec->ema_rating - KPX_Bal_FindRecord(&st, "Ace")->ema_rating) < 0.05f,
          "Ace EMA & rounds survive save/load");

    /* LRU eviction caps at KPX_BAL_MAX_HISTORY (256) and keeps recent players */
    for (i = 0; i < 300; i++)
    {
        char nm[32];
        snprintf(nm, sizeof(nm), "Player_%03d", i);
        KPX_Bal_RecordPerformance(&st2, -1, nm, 0, 1050.0f, 1, 1, 0, 0, 1700001000LL + i);
    }
    CHECK(st2.count == KPX_BAL_MAX_HISTORY, "history capped at 256");
    CHECK(KPX_Bal_FindRecord(&st2, "Player_299") != NULL, "most recent player retained");
    CHECK(KPX_Bal_FindRecord(&st2, "Player_000") == NULL, "oldest player evicted by LRU");

    remove(path);
}

static void test_stacked_4v4_split_and_hysteresis (void)
{
    kpx_bal_store_t st;
    kpx_bal_player_t p[8];
    kpx_bal_result_t res;
    const char *names[8] = { "Pro1", "Pro2", "Pro3", "Pro4", "Low1", "Low2", "Low3", "Low4" };
    float perfs[8] = { 1600, 1520, 1440, 1360, 860, 840, 800, 760 };
    int i, t1 = 0, t2 = 0;

    KPX_Bal_Init(&st, NULL);
    for (i = 0; i < 8; i++)
    {
        int r;
        for (r = 0; r < 6; r++)
            KPX_Bal_RecordPerformance(&st, i, names[i], 0, perfs[i], 1, 1, 0, 0, 1700000000LL + r);
        memset(&p[i], 0, sizeof(p[i]));
        p[i].slot = i;
        p[i].name = names[i];
        p[i].team = (i < 4) ? 1 : 2; /* completely stacked! */
    }

    CHECK(KPX_Bal_ComputeBalance(&st, p, 8, &res) > 0, "stacked 4v4 triggers swaps");
    for (i = 0; i < 8; i++)
    {
        if (p[i].team == 1) t1++;
        else if (p[i].team == 2) t2++;
    }
    CHECK(t1 == 4 && t2 == 4, "4v4 maintains equal team counts");
    CHECK(res.after_diff < 80.0f && res.after_diff < res.before_diff * 0.1f, "4v4 skill diff dramatically reduced");
    CHECK(res.swaps <= 4, "minimal-churn orientation used (at most 4 players moved, 2 per team)");

    /* Running balance again on already-balanced teams must do ZERO swaps (hysteresis) */
    CHECK(KPX_Bal_ComputeBalance(&st, p, 8, &res) == 0, "already balanced 4v4 triggers 0 swaps");
}

static void test_odd_count_and_human_bot_mix (void)
{
    kpx_bal_store_t st;
    kpx_bal_player_t p[6];
    kpx_bal_result_t res;
    int i, h1 = 0, h2 = 0, n1 = 0, n2 = 0;

    KPX_Bal_Init(&st, NULL);
    /* 4 humans all on team 1, 2 bots on team 2 -> must become 2 humans + 1 bot per team */
    {
        const char *names[6] = { "H1", "H2", "H3", "H4", "+BotA", "+BotB" };
        float perfs[6] = { 1450, 1300, 1000, 900, 950, 950 };
        for (i = 0; i < 6; i++)
        {
            KPX_Bal_RecordPerformance(&st, i, names[i], i >= 4, perfs[i], 1, 1, 0, 0, 1700000000LL);
            memset(&p[i], 0, sizeof(p[i]));
            p[i].slot = i;
            p[i].name = names[i];
            p[i].team = (i < 4) ? 1 : 2;
            p[i].is_bot = (i >= 4) ? 1 : 0;
        }
    }

    CHECK(KPX_Bal_ComputeBalance(&st, p, 6, &res) > 0, "humans vs bots stack gets rebalanced");
    for (i = 0; i < 6; i++)
    {
        if (p[i].team == 1) { n1++; if (!p[i].is_bot) h1++; }
        else { n2++; if (!p[i].is_bot) h2++; }
    }
    CHECK(n1 == 3 && n2 == 3, "total counts 3v3");
    CHECK(h1 == 2 && h2 == 2, "human counts 2v2 (bots split evenly)");
    CHECK(res.after_diff < 120.0f, "human+bot skill split balanced");

    /* 3v1 uneven human counts must fix to 2v2 even when ratings are equal */
    for (i = 0; i < 4; i++)
    {
        memset(&p[i], 0, sizeof(p[i]));
        p[i].slot = i;
        p[i].name = (i == 0) ? "A" : (i == 1 ? "B" : (i == 2 ? "C" : "D"));
        p[i].team = (i < 3) ? 1 : 2;
    }
    KPX_Bal_Init(&st, NULL);
    CHECK(KPX_Bal_ComputeBalance(&st, p, 4, &res) == 1, "3v1 moves exactly 1 player to make 2v2");

    /* 2v0 same-team pair must split to 1v1 */
    KPX_Bal_Init(&st, NULL);
    memset(p, 0, sizeof(p));
    p[0].slot = 0; p[0].name = "P1"; p[0].team = 1;
    p[1].slot = 1; p[1].name = "P2"; p[1].team = 1;
    CHECK(KPX_Bal_ComputeBalance(&st, p, 2, &res) == 1, "2v0 splits to 1v1 with 1 swap");
    CHECK((p[0].team == 1 && p[1].team == 2) || (p[0].team == 2 && p[1].team == 1), "2v0 produces 1v1");
}

static void test_anti_pingpong_and_pick_join (void)
{
    kpx_bal_store_t st;
    kpx_bal_player_t p[4];
    kpx_bal_result_t res;
    int i, join_team;

    KPX_Bal_Init(&st, NULL);
    /* Equal-rated players in 3v1: player 0 was just swapped last round, so balancer should move 1 or 2 instead */
    for (i = 0; i < 4; i++)
    {
        memset(&p[i], 0, sizeof(p[i]));
        p[i].slot = i;
        p[i].name = (i == 0) ? "JustMoved" : (i == 1 ? "Stay1" : (i == 2 ? "Stay2" : "Solo"));
        p[i].team = (i < 3) ? 1 : 2;
    }
    KPX_Bal_RecordPerformance(&st, 0, "JustMoved", 0, 1000.0f, 1, 1, 0, 0, 1700000000LL);
    st.round_seq = 5;
    st.slots[0].last_swap_round = 5;

    CHECK(KPX_Bal_ComputeBalance(&st, p, 4, &res) == 1, "3v1 moves 1 player");
    CHECK(p[0].swapped == 0, "recently swapped player is protected from ping-pong");

    /* PickJoinTeam tie-breaker picks weaker team when counts are equal */
    KPX_Bal_Init(&st, NULL);
    KPX_Bal_RecordPerformance(&st, 0, "Strong", 0, 1600.0f, 5, 0, 0, 1, 1700000000LL);
    KPX_Bal_RecordPerformance(&st, 1, "Weak", 0, 750.0f, 0, 5, 0, -1, 1700000000LL);
    memset(p, 0, sizeof(p));
    p[0].slot = 0; p[0].name = "Strong"; p[0].team = 1;
    p[1].slot = 1; p[1].name = "Weak";   p[1].team = 2;
    join_team = KPX_Bal_PickJoinTeam(&st, p, 2, "Newcomer", 0);
    CHECK(join_team == 2, "equal-count join tiebreaker assigns weaker team");
}

static void test_large_lobby_24 (void)
{
    kpx_bal_store_t st;
    kpx_bal_player_t p[24];
    char names[24][24];
    kpx_bal_result_t res;
    int i, t1 = 0, t2 = 0;

    KPX_Bal_Init(&st, NULL);
    for (i = 0; i < 24; i++)
    {
        float perf = (i < 12) ? (1450.0f + (float)i * 15.0f) : (750.0f + (float)(i - 12) * 15.0f);
        snprintf(names[i], sizeof(names[i]), "Big_%02d", i);
        KPX_Bal_RecordPerformance(&st, i, names[i], 0, perf, 2, 1, 0, 0, 1700000000LL);
        memset(&p[i], 0, sizeof(p[i]));
        p[i].slot = i;
        p[i].name = names[i];
        p[i].team = (i < 12) ? 1 : 2;
    }

    CHECK(KPX_Bal_ComputeBalance(&st, p, 24, &res) > 0, "24-player stacked lobby rebalances");
    for (i = 0; i < 24; i++)
    {
        if (p[i].team == 1) t1++;
        else t2++;
    }
    CHECK(t1 == 12 && t2 == 12, "24-player lobby stays 12v12");
    CHECK(res.after_diff < 120.0f, "24-player heuristic + 2-opt achieves tight balance");
}

static void test_bagman_and_tdm_perf_formulas (void)
{
    float bm_mvp = KPX_Bal_ComputePerfBagman(28, 6, 2600, 800, 10.0f, 1);
    float bm_low = KPX_Bal_ComputePerfBagman(3, 15, 100, 0, 10.0f, -1);
    float tdm_mvp = KPX_Bal_ComputePerfTDM(30, 8, 10.0f, 1);
    float tdm_low = KPX_Bal_ComputePerfTDM(4, 18, 10.0f, -1);

    CHECK(bm_mvp > 1300.0f && bm_low < 850.0f, "Bagman perf formula separates MVP vs struggling player");
    CHECK(tdm_mvp > 1300.0f && tdm_low < 850.0f, "TDM perf formula separates MVP vs struggling player");
}

int main (void)
{
    test_name_normalization_and_bots();
    test_ema_and_persistence();
    test_stacked_4v4_split_and_hysteresis();
    test_odd_count_and_human_bot_mix();
    test_anti_pingpong_and_pick_join();
    test_large_lobby_24();
    test_bagman_and_tdm_perf_formulas();

    if (g_fails == 0)
    {
        printf("balance_test: ALL PASS\n");
        return 0;
    }
    fprintf(stderr, "balance_test: %d FAILURES\n", g_fails);
    return 1;
}
