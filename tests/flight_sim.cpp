// Whole-plugin ocean flight simulator. The REAL WXPlane plugin code runs (fetcher threads included) against a made-up but physically consistent
// atmosphere over real Pacific airports, on a virtual clock (1 tick = 1 s of flight, hours in seconds). HBASE = a prepared copy of tests/harness.cpp
// in which XPLMFindDataRef/GetDatavf/SetDatavf/SetDataf/GetDataf, curl_easy_perform and main are renamed base_* (flight_prep.py).
// Made 2026-12/2027-01 for altitude fluctuations over the Pacific. Example: flight_sim name=x epoch=500000 "route=PHNL PGUM" min=240 fl=350
// low=25,-175,0,0.5,-25,300 (a low: position, degrees per hour, hPa, radius nm). FLIGHT_LOGS=folder keeps WXPlane's log lines.
#include <sys/syscall.h>
#include <sys/time.h>
#include <random>
#include <functional>
#include <set>
#ifndef TAG
#define TAG ""
#endif
#include HBASE
// ------------------------------------------------------------------ virtual clock
static std::atomic<long long> V{0};           // ns since start
static long long V0real = 0; static std::thread::id g_mainId;
static long long rawNow(int c) { timespec t; syscall(SYS_clock_gettime, c, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
static bool g_vclock = false;
extern "C" int clock_gettime(clockid_t c, struct timespec* t) noexcept {
    if (!g_vclock || (c != CLOCK_REALTIME && c != CLOCK_MONOTONIC)) return (int)syscall(SYS_clock_gettime, c, t);
    const long long n = V.load() + (c == CLOCK_REALTIME ? V0real : 1000000000000LL); t->tv_sec = n / 1000000000LL; t->tv_nsec = n % 1000000000LL; return 0;
}
extern "C" time_t time(time_t* p) noexcept { timespec t; clock_gettime(CLOCK_REALTIME, &t); if (p) *p = t.tv_sec; return t.tv_sec; }
extern "C" int gettimeofday(struct timeval* tv, void*) noexcept { timespec t; clock_gettime(CLOCK_REALTIME, &t); tv->tv_sec = t.tv_sec; tv->tv_usec = t.tv_nsec / 1000; return 0; }
static void rawSleep(long us) { timespec t{us / 1000000, (us % 1000000) * 1000}; syscall(SYS_nanosleep, &t, nullptr); }
static std::atomic<bool> g_ending{false};
#include <dirent.h>
#include <fcntl.h>
static std::mutex g_slM; static std::map<int,long long> g_sl; static bool g_hold = true; static long g_held = 0;
static void holdClock() {   // until no other thread is running or due to wake
    if (!g_hold) { rawSleep(150); return; }
    static const int me = (int)syscall(SYS_gettid); static int fd = open("/proc/self/task", O_RDONLY | O_DIRECTORY);
    for (int tries = 0; tries < 40000; ++tries) {
        bool busy = false; std::map<int,long long> sl; { std::lock_guard<std::mutex> l(g_slM); sl = g_sl; }
        char buf[4096]; lseek(fd, 0, SEEK_SET); long n;
        while (!busy && (n = syscall(SYS_getdents64, fd, buf, sizeof buf)) > 0)
            for (long o = 0; o < n && !busy;) { struct D { unsigned long ino; long off; unsigned short len; unsigned char ty; char nm[1]; }* d = (D*)(buf + o); o += d->len; const int id = atoi(d->nm); if (id <= 0 || id == me) continue;
                auto it = sl.find(id); if (it != sl.end()) { if (V.load() >= it->second) busy = true; continue; }
                char p[64], st[256]; std::snprintf(p, sizeof p, "/proc/self/task/%d/stat", id); int f = open(p, O_RDONLY); if (f < 0) continue; const long k = read(f, st, 255); close(f); if (k <= 0) continue; st[k] = 0; const char* q = std::strrchr(st, ')'); if (q && (q[2] == 'R' || q[2] == 'D')) busy = true; }
        if (!busy) return; ++g_held; rawSleep(50);
    }
}
static int vsleep(const timespec* rq) {
    if (!g_vclock || std::this_thread::get_id() == g_mainId) return (int)syscall(SYS_nanosleep, rq, nullptr);
    const long long end = V.load() + rq->tv_sec * 1000000000LL + rq->tv_nsec; const int id = (int)syscall(SYS_gettid); { std::lock_guard<std::mutex> l(g_slM); g_sl[id] = end; } while (V.load() < end && !g_ending) rawSleep(100); { std::lock_guard<std::mutex> l(g_slM); g_sl.erase(id); } return 0;
}
#include <dlfcn.h>
#include <cerrno>
static bool g_cvfix = true;
extern "C" int pthread_cond_clockwait(pthread_cond_t* c, pthread_mutex_t* m, clockid_t k, const struct timespec* abs) noexcept(false) {
    typedef int (*Fn)(pthread_cond_t*, pthread_mutex_t*, clockid_t, const struct timespec*); static Fn real = (Fn)dlsym(RTLD_NEXT, "pthread_cond_clockwait");
    if (!g_vclock || !g_cvfix) return real(c, m, k, abs);
    const long long end = abs->tv_sec * 1000000000LL + abs->tv_nsec - (k == CLOCK_REALTIME ? V0real : 1000000000000LL); const int id = (int)syscall(SYS_gettid); int rc = ETIMEDOUT;
    { std::lock_guard<std::mutex> l(g_slM); g_sl[id] = end; }
    while (V.load() < end) { timespec t; syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &t); t.tv_nsec += 300000; if (t.tv_nsec >= 1000000000L) { t.tv_nsec -= 1000000000L; ++t.tv_sec; } const int q = real(c, m, CLOCK_MONOTONIC, &t); if (q != ETIMEDOUT) { rc = q; break; } if (g_ending) { rc = 0; break; } }
    { std::lock_guard<std::mutex> l(g_slM); g_sl.erase(id); } return rc;
}
extern "C" int nanosleep(const struct timespec* rq, struct timespec*) { return vsleep(rq); }
extern "C" int clock_nanosleep(clockid_t, int fl, const struct timespec* rq, struct timespec*) { if (fl) return 0; return vsleep(rq); }
// ------------------------------------------------------------------ scenario
struct Low { double lat, lon, vlat, vlon, dep, rad, grow; };   // start position, degrees per hour, hPa (negative: a low), nm, hPa per hour
struct Win { std::string what; double a, b; };                 // minutes: model / metar / all down; slow
struct Opt {
    std::vector<std::pair<double, double>> route; std::vector<std::pair<double, double>> fl;   // (minute, FL)
    double gs = 480, minutes = 240, accel = 1, modelBias = 0, modelNoise = 0.6, runJump = 0, stBias = 0, xpReset = 0, xpTemp = 0, flaky = 0, teleportAt = -1, dlS = 8, warm = 0;
    int seed = 1, every = 0; std::vector<Low> lows; std::vector<Win> wins; std::string cfg, csv, badSt, drop; double badBy = 0; bool empty = false, verbose = false; std::string name = "flight"; double teleLat = 0, teleLon = 0; bool refresh = false; double refreshEvery = 0;
} O;
struct Apt { const char* id; double lat, lon, elev; bool us; int per; };   // per: minutes between reports
static const Apt kApt[] = {
 {"PHNL",21.32,-157.92,4,1,60},{"PHOG",20.90,-156.43,16,1,60},{"PHTO",19.72,-155.05,12,1,60},{"PHLI",21.98,-159.34,46,1,60},{"PHKO",19.74,-156.05,14,1,60},{"PMDY",28.20,-177.38,4,1,60},{"PWAK",19.28,166.64,4,1,60},
 {"PGUM",13.48,144.80,91,1,60},{"PGSN",15.12,145.73,65,1,60},{"PGRO",14.17,145.24,185,1,60},{"PKMJ",7.06,171.27,2,1,60},{"PKWA",8.72,167.73,3,1,60},{"PTKK",7.46,151.84,3,1,60},{"PTPN",6.99,158.21,3,1,60},{"PTSA",5.36,162.96,2,1,60},{"PTRO",7.37,134.54,54,1,60},{"PTYA",9.50,138.08,30,1,60},
 {"NSTU",-14.33,-170.71,9,1,60},{"NSFA",-13.83,-172.01,18,0,60},{"NFFN",-17.76,177.44,18,0,60},{"NFNA",-18.04,178.56,5,0,60},{"NFTF",-21.24,-175.15,38,0,60},{"NIUE",-19.08,-169.93,64,0,60},{"NCRG",-21.20,-159.81,6,0,60},{"NTAA",-17.55,-149.61,2,0,60},{"NWWW",-22.01,166.21,16,0,30},{"NVVV",-17.70,168.32,21,0,60},{"AGGH",-9.43,160.05,8,0,60},{"ANYN",-0.55,166.92,7,0,180},{"NGTA",1.38,173.15,3,0,180},{"NGFU",-8.52,179.20,3,0,180},{"PLCH",1.99,-157.35,2,0,180},{"SCIP",-27.16,-109.42,69,0,60},
 {"AYPY",-9.44,147.22,38,0,60},{"AYMH",-5.83,144.30,1642,0,60},{"WAJJ",-2.58,140.52,89,0,60},{"WABB",-1.19,136.11,7,0,60},{"WAPP",-3.71,128.09,10,0,60},{"WAMM",1.55,124.93,80,0,60},{"WAAA",-5.06,119.55,14,0,30},{"WADD",-8.75,115.17,4,0,30},{"WARR",-7.38,112.79,3,0,30},{"WIII",-6.13,106.66,10,0,30},{"WALL",-1.27,116.89,4,0,30},{"WATT",-10.17,123.67,102,0,60},{"WBGG",1.48,110.35,27,0,30},{"WBKK",5.94,116.05,3,0,30},{"WSSS",1.36,103.99,7,0,30},{"WIMM",3.64,98.89,7,0,30},
 {"RPLL",14.51,121.02,23,0,60},{"RPVM",10.31,123.98,9,0,60},{"RPMD",7.13,125.65,29,0,60},{"VVTS",10.82,106.65,10,0,30},{"VHHH",22.31,113.91,9,0,30},{"RCTP",25.08,121.23,33,0,30},{"RCKH",22.58,120.35,9,0,30},{"ROAH",26.20,127.65,4,0,30},{"RJFF",33.59,130.45,10,0,30},{"RJBB",34.43,135.24,5,0,30},{"RJAA",35.77,140.39,41,0,30},{"RJTT",35.55,139.78,6,0,30},{"RJCC",42.78,141.69,25,0,30},{"RJSS",38.14,140.92,5,0,60},{"RJAW",24.78,141.32,113,0,60},{"ROIG",24.40,124.24,30,0,60},{"UHHH",48.53,135.19,74,0,30},{"UHSS",46.89,142.72,18,0,60},{"UHPP",53.17,158.45,39,0,60},{"UHMM",59.91,150.72,175,0,60},
 {"PASY",52.71,174.11,30,1,60},{"PADK",51.88,-176.65,5,1,60},{"PASN",57.17,-170.22,19,1,60},{"PADU",53.90,-166.54,7,1,60},{"PACD",55.21,-162.72,30,1,60},{"PAKN",58.68,-156.65,22,1,60},{"PADQ",57.75,-152.49,24,1,60},{"PANC",61.17,-149.99,46,1,60},{"PABE",60.78,-161.84,38,1,60},{"PAYA",59.50,-139.66,10,1,60},{"PASI",57.05,-135.36,8,1,60},
 {"CYZT",50.68,-127.37,22,1,60},{"CYVR",49.19,-123.18,4,1,60},{"KUIL",47.94,-124.56,56,1,60},{"KSEA",47.45,-122.31,132,1,60},{"KAST",46.16,-123.88,3,1,60},{"KPDX",45.59,-122.60,9,1,60},{"KOTH",43.42,-124.25,5,1,60},{"KACV",40.98,-124.11,66,1,60},{"KSFO",37.62,-122.37,4,1,60},{"KOAK",37.72,-122.22,3,1,60},{"KMRY",36.59,-121.84,78,1,60},{"KSBA",34.43,-119.84,3,1,60},{"KLAX",33.94,-118.41,38,1,60},{"KSAN",32.73,-117.19,5,1,60},
 {"NZAA",-37.01,174.79,7,0,30},{"NZWN",-41.33,174.81,12,0,30},{"NZCH",-43.49,172.53,37,0,30},{"YSNF",-29.04,167.94,113,0,60},{"YLHI",-31.54,159.08,2,0,60},{"YSSY",-33.95,151.18,6,0,30},{"YBBN",-27.38,153.12,4,0,30},{"YBCS",-16.89,145.76,3,0,30},{"YPDN",-12.41,130.88,31,0,30},{"YMML",-37.67,144.84,132,0,30},{"SCEL",-33.39,-70.79,474,0,60},{"NTTG",-14.95,-147.66,3,0,180},{"NTTB",-16.44,-151.75,3,0,60}};
static double hrs() { return V.load() / 3.6e12; }
static double sm(double a, double b, double c) { return std::sin(a) * std::cos(b * 1.3 + 1) * std::sin(c * 0.7 + a * 0.3 + 2); }
static double truthP(double la, double lo, double h) {
    double p = 1010.5 + 9 * std::exp(-std::pow((std::fabs(la) - 32) / 13, 2)) - 5 * std::exp(-std::pow((std::fabs(la) - 60) / 10, 2)) + 1.2 * std::sin(2 * M_PI * (h + lo / 15.0) / 12.0) * std::cos(la * M_PI / 180);   // the daily pressure tide
    for (const auto& w : O.lows) { double L = w.lon + w.vlon * h; L = std::remainder(L, 360.0); const double d = wx::distNm(la, lo, w.lat + w.vlat * h, L) / w.rad; p += (w.dep + w.grow * h) * std::exp(-0.5 * d * d); }
    return p;
}
static double truthT(double z, double la, double lo, double h) {
    double t0 = 28 - 0.0125 * la * la, ztr = 16500 - 5500 / (1 + std::exp(-(std::fabs(la) - 35) / 3.0));
    double k = 0; for (const auto& w : O.lows) { double L = std::remainder(w.lon + w.vlon * h, 360.0); const double d = wx::distNm(la, lo, w.lat + w.vlat * h, L) / w.rad; k += (w.dep + w.grow * h) * std::exp(-0.5 * d * d); }
    t0 += 0.15 * k; ztr += 50 * k; ztr = std::max(7500.0, ztr);
    return t0 - 0.0065 * std::min(z, ztr);
}
static double zOfP(double slp, double p, const std::function<double(double)>& T) { double lnp = std::log(slp / p) * 287.053 / 9.80665, s = 0, z = 0; for (; z < 25000;) { const double i = 50.0 / (T(z + 25) + 273.15); if (s + i >= lnp) return z + 50 * (lnp - s) / i; s += i; z += 50; } return z; }
static double flPa(double fl) { const double m = fl * 30.48; return m <= 11000 ? 1013.25 * std::pow(1 - 0.0065 * m / 288.15, 5.25588) : 226.321 * std::exp(-(m - 11000) / 6341.62); }
static double zTrue(double fl, double la, double lo, double h) { return zOfP(truthP(la, lo, h), flPa(fl), [&](double z) { return truthT(z, la, lo, h); }); }
// ------------------------------------------------------------------ network
static std::atomic<int> g_nMetar{0}, g_nModel{0}, g_nFail{0};
static bool down(const char* w) { const double m = hrs() * 60; for (const auto& x : O.wins) if ((x.what == w || x.what == "all") && m >= x.a && m < x.b) return true; if (O.flaky > 0) { static std::mutex mx; static std::mt19937 r(O.seed * 7 + 1); std::lock_guard<std::mutex> l(mx); return std::uniform_real_distribution<>(0, 1)(r) < O.flaky; } return false; }
static std::vector<double> listOf(const std::string& u, const char* k) { std::vector<double> v; const char* s = std::strstr(u.c_str(), k); if (!s) return v; s += std::strlen(k); for (;;) { char* x; v.push_back(std::strtod(s, &x)); s = x; if (*s != ',') break; ++s; } return v; }
int curl_easy_perform(CURL* c) {
    Easy* e = (Easy*)c; const std::string& u = e->url;
    { timespec t{(long)O.dlS, 0}; vsleep(&t); }
    auto send = [&](const std::string& b) { e->status = 200; e->wf((char*)b.data(), 1, b.size(), e->wd); return 0; };
    if (u.find("/data/metar?bbox") != std::string::npos) {
        if (down("metar")) { ++g_nFail; e->status = 502; return 0; }
        ++g_nMetar;
        double a0 = 0, o0 = 0, a1 = 0, o1 = 0; std::sscanf(u.c_str() + u.find("bbox=") + 5, "%lf,%lf,%lf,%lf", &a0, &o0, &a1, &o1);
        std::string b = "["; const long now = (long)time(nullptr); int i = 0;
        for (const auto& s : kApt) { ++i;
            if (O.empty || !(s.lat >= a0 && s.lat <= a1 && s.lon >= o0 && s.lon <= o1)) continue;
            if (O.drop.find(s.id) != std::string::npos && ((long)(hrs() * 60 / 15) & 1)) continue;   // a station that comes and goes every 15 min
            const long per = s.per * 60, ph = (s.us ? 53 : 0) * 60 % per; long ob = ((now - 300 - ph) / per) * per + ph; const double h = (ob - V0real / 1000000000LL) / 3600.0;
            double p = truthP(s.lat, s.lon, h) + O.stBias * sm(i, i * 2, i * 3) * 2; if (O.badSt.find(s.id) != std::string::npos) p += O.badBy;
            const double q = p;   // sea-level stations: QNH = MSL pressure near enough
            const double T = truthT(s.elev, s.lat, s.lon, h); std::tm g{}; time_t ot = ob; gmtime_r(&ot, &g); char r[64], tt[32], B[420];
            if (s.us) std::snprintf(r, sizeof r, "A%04.0f", std::floor(q / 33.8639 * 100)); else std::snprintf(r, sizeof r, "Q%04.0f", std::floor(q));
            std::snprintf(tt, sizeof tt, "%s%02d/%s%02d", T < -0.5 ? "M" : "", (int)std::lround(std::fabs(T)), T - 4 < -0.5 ? "M" : "", (int)std::lround(std::fabs(T - 4)));
            std::snprintf(B, sizeof B, "%s{\"icaoId\":\"%s\",\"obsTime\":%ld,\"lat\":%.3f,\"lon\":%.3f,\"elev\":%.0f,\"rawOb\":\"%s %02d%02d%02dZ 09012KT %s FEW020 %s %s\"}", b.size() > 1 ? "," : "", s.id, ob, s.lat, s.lon, s.elev, s.id, g.tm_mday, g.tm_hour, g.tm_min, s.us ? "10SM" : "9999", tt, r); b += B; }
        return send(b + "]");
    }
    if (u.find("open-meteo.com") != std::string::npos) {
        if (down("model")) { ++g_nFail; e->status = 429; return 0; }
        ++g_nModel;
        const auto la = listOf(u, "latitude="), lo = listOf(u, "longitude="); const bool cloud = u.find("pressure_msl") != std::string::npos, snow = u.find("hourly=snow_depth") != std::string::npos;
        static const int lv[] = {1000, 975, 950, 925, 900, 850, 800, 750, 700, 650, 600, 550, 500, 450, 400, 350, 300, 250, 200, 150, 100, 70};
        const long t0 = ((long)time(nullptr) / 3600) * 3600; std::string b = "["; char q[300];
        for (size_t i = 0; i < la.size() && i < lo.size(); ++i) {
            double elev = 0; for (const auto& s : kApt) if (s.elev > 300 && wx::distNm(la[i], lo[i], s.lat, s.lon) < 40) elev = s.elev;
            std::snprintf(q, sizeof q, "%s{\"latitude\":%.4f,\"longitude\":%.4f,\"elevation\":%.1f,\"hourly\":{\"time\":[%ld,%ld]", i ? "," : "", la[i], lo[i], elev, t0, t0 + 3600); b += q;
            auto put = [&](const std::string& n, const char* f, double a, double c2) { char x[40], y[40]; std::snprintf(x, sizeof x, f, a); std::snprintf(y, sizeof y, f, c2); b += ",\"" + n + "\":[" + x + "," + y + "]"; };
            double p[2], h[2]; for (int k = 0; k < 2; ++k) { h[k] = (t0 + 3600 * k - V0real / 1000000000LL) / 3600.0; const double run = std::floor((h[k] + 3) / 6); p[k] = truthP(la[i], lo[i], h[k]) + O.modelBias + O.modelNoise * 2 * sm(la[i] * 0.5 + O.seed, lo[i] * 0.4, run * (O.runJump > 0 ? 1 : 0)) + O.runJump * std::sin(run * 2.3 + O.seed); }
            if (snow) { put("snow_depth", "%.2f", 0, 0); b += "}}"; continue; }
            for (int l : lv) { const std::string n = std::to_string(l) + "hPa"; if (u.find("_" + n) == std::string::npos) continue; double z[2], T[2]; for (int k = 0; k < 2; ++k) { z[k] = p[k] <= l ? 0 : zOfP(p[k], l, [&](double zz) { return truthT(zz, la[i], lo[i], h[k]); }); T[k] = truthT(z[k], la[i], lo[i], h[k]) + 0.5 * O.modelNoise * sm(la[i], lo[i], l); }
                put("geopotential_height_" + n, "%.0f", z[0], z[1]);
                if (cloud) put("cloud_cover_" + n, "%.0f", l >= 850 ? 30 : 5, l >= 850 ? 30 : 5);
                else { put("wind_speed_" + n, "%.1f", 15 + (1000 - l) * 0.06, 15 + (1000 - l) * 0.06); put("wind_direction_" + n, "%.0f", 265, 265); put("temperature_" + n, "%.1f", T[0], T[1]); } }
            if (cloud) { put("temperature_2m", "%.1f", truthT(0, la[i], lo[i], h[0]), truthT(0, la[i], lo[i], h[1])); put("dew_point_2m", "%.1f", truthT(0, la[i], lo[i], h[0]) - 3, truthT(0, la[i], lo[i], h[1]) - 3); put("pressure_msl", "%.1f", p[0], p[1]); put("wind_speed_10m", "%.1f", 14, 14); put("wind_direction_10m", "%.0f", 90, 90); put("wind_gusts_10m", "%.1f", 18, 18); put("visibility", "%.0f", 24140, 24140); put("precipitation", "%.1f", 0, 0); put("snowfall", "%.1f", 0, 0); put("weather_code", "%.0f", 2, 2); }
            b += "}}";
        }
        return send(b + "]");
    }
    e->status = 404; return 0;
}
// ------------------------------------------------------------------ X-Plane's base temperatures
static const float kLv[13] = {0, 500, 1000, 1500, 2000, 3000, 4000, 5000, 6000, 8000, 10000, 12000, 15000};
static double g_maxJump = 0, g_maxOff = 0;   // maxjump=ft, maxoff=hPa: a test - the exit code is 1 when a jump, or the records' pressure at the end, is more than that
static double g_lag = 0, g_pendAt = -1; static float g_pendV = 0;   // lag=S: X-Plane takes a new base pressure only S s after it was written (customer log 2026-12-12)
static double g_gsMs=0,g_trk=0; static bool g_fixTrk=true; static double g_epoch=0; static bool g_fixFl=true; static float g_T[13]; static float g_slpSet = 0; static int g_slpWrites = 0, g_tWrites = 0;
XPLMDataRef XPLMFindDataRef(const char* n) { if (std::strstr(n, "region/temperatures_aloft_deg_c")) return (void*)500; if (std::strstr(n, "region/wind_") || std::strstr(n, "region/tropo_")) return (void*)501; if (g_fixTrk && std::strstr(n,"position/groundspeed")) return (void*)502; if (g_fixTrk && std::strstr(n,"position/hpath")) return (void*)503; return base_XPLMFindDataRef(n); }
float XPLMGetDataf(XPLMDataRef r) { if (r==(void*)502) return (float)g_gsMs; if (r==(void*)503) return (float)g_trk; return base_XPLMGetDataf(r); }
int XPLMGetDatavf(XPLMDataRef r, float* o, int off, int n) { if (r == (void*)500) { if (!o) return 13; for (int i = 0; i < n && off + i < 13; ++i) o[i] = g_T[off + i]; return n; } if (r == (void*)501) { if (o) for (int i = 0; i < n; ++i) o[i] = 0; return 13; } return base_XPLMGetDatavf(r, o, off, n); }
void XPLMSetDatavf(XPLMDataRef r, float* v, int off, int n) { if (r == (void*)500) { for (int i = 0; i < n && off + i < 13; ++i) g_T[off + i] = v[i]; ++g_tWrites; return; } if (r == (void*)501) return; base_XPLMSetDatavf(r, v, off, n); }
void XPLMSetDataf(XPLMDataRef r, float v) { if (r == (void*)501) return; if (r == (void*)86) { ++g_slpWrites; g_slpSet = v; if (g_lag > 0) { g_pendV = v; if (g_pendAt < 0) g_pendAt = V.load() / 1e9 + g_lag; return; } } base_XPLMSetDataf(r, v); }
// the sea-level pressure at the aircraft, three readings of how X-Plane uses records and base (undocumented): 0 base only, 1 records covering the spot, 2 records with base showing through
static bool g_recT=false,g_soft=false; static float g_mixT[13];
static double slpX(double la, double lo, int mode) {
    std::memcpy(g_mixT,g_T,sizeof g_mixT); if (mode == 0) return g_baseSlp / 100.0; double st[13]={0};
    double sw = 0, sv = 0;
    for (const auto& kv : g_active) { const Call& c = kv.second; if (!(c.info.pressure_sl > 0) || !(c.info.radius_nm > 0) || std::fabs(c.lat - la) > 2) continue; const double d = wx::distNm(la, lo, c.lat, c.lon); if (d >= c.info.radius_nm) continue; const double x = d / c.info.radius_nm, w = mode == 2 ? (1 - x) * (1 - x) : (x <= 0.5 ? 1 : 2 * (1 - x)); sw += w; sv += w * c.info.pressure_sl / 100.0; for (int k=0;k<13;++k) st[k]+=w*(c.info.temp_layers[k]>-273?c.info.temp_layers[k]:g_T[k]); }
    const double b = mode == 2 ? std::max(0.0, 1 - sw) : g_soft ? std::max(0.0,1-sw) : (sw > 0 ? 0 : 1); if (g_recT) for (int k=0;k<13;++k) g_mixT[k]=(float)((st[k]+b*g_T[k])/(sw+b)); return (sv + b * g_baseSlp / 100.0) / (sw + b);
}
static double zX(double fl, double slp, const float* TT) { return zOfP(slp, flPa(fl), [TT](double z) { for (int k = 1; k < 13; ++k) if (z <= kLv[k]) return TT[k - 1] + (z - kLv[k - 1]) / (kLv[k] - kLv[k - 1]) * (TT[k] - TT[k - 1]) + 0.0; return (double)TT[12]; }); }
struct Track {   // what the altimeter does at a held flight level, in feet
    std::vector<double> cum; double acc = 0, dev = 0, vs = 0, maxDev = 0, maxStep = 0; int alert200 = 0; bool in200 = false; double tStep = 0, tDev = 0; double lastSlow = 0;
    // X-Plane fades changes in: `fade` s first-order lag in front of the autopilot
    double lag = 0, fade = 0;
    void add(double stepFt, double min, bool count) {
        acc += stepFt; cum.push_back(acc);
        if (!count) { lag = acc; dev = 0; vs = 0; return; }
        if (std::fabs(stepFt) > maxStep) { maxStep = std::fabs(stepFt); tStep = min; }
        const double l0 = lag; lag += fade > 0 ? (acc - lag) / fade : (acc - lag);
        dev += lag - l0; const double cmd = std::max(-16.7, std::min(16.7, dev / 8)); vs += std::max(-1.6, std::min(1.6, cmd - vs)); dev -= vs;   // autopilot: 1000 fpm at most, 0.05 g
        if (std::fabs(dev) > maxDev) { maxDev = std::fabs(dev); tDev = min; }
        const bool a = std::fabs(dev) > 200; if (a && !in200) ++alert200; in200 = a ? true : std::fabs(dev) > 100 ? in200 : false;
    }
    double in(int s, double* at = nullptr, size_t from = 0) const { double m = 0; for (size_t i = from; i + s < cum.size(); ++i) { const double d = std::fabs(cum[i + s] - cum[i]); if (d > m) { m = d; if (at) *at = (i) / 60.0; } } return m; }
};
static std::pair<double, double> gc(std::pair<double, double> a, std::pair<double, double> b, double f) {
    const double R = M_PI / 180; auto v = [&](std::pair<double, double> p) { return std::array<double, 3>{std::cos(p.first * R) * std::cos(p.second * R), std::cos(p.first * R) * std::sin(p.second * R), std::sin(p.first * R)}; };
    auto A = v(a), B = v(b); const double d = std::acos(std::max(-1.0, std::min(1.0, A[0] * B[0] + A[1] * B[1] + A[2] * B[2]))); if (d < 1e-9) return a; const double s = std::sin(d), x = std::sin((1 - f) * d) / s, y = std::sin(f * d) / s;
    const double X = x * A[0] + y * B[0], Y = x * A[1] + y * B[1], Z = x * A[2] + y * B[2]; return {std::atan2(Z, std::hypot(X, Y)) / R, std::atan2(Y, X) / R};
}
int main(int argc, char** argv) {
    g_mainId = std::this_thread::get_id();
    auto nums = [](const std::string& s) { std::vector<double> v; const char* p = s.c_str(); while (*p) { char* x; double d = std::strtod(p, &x); if (x == p) { ++p; continue; } v.push_back(d); p = x; } return v; };
    std::map<std::string, std::function<void(const std::string&)>> H = {
        {"name", [&](auto& s) { O.name = s; }}, {"route", [&](auto& s) { size_t a = 0; while (a < s.size()) { size_t e = s.find(' ', a); if (e == std::string::npos) e = s.size(); const std::string w = s.substr(a, e - a); a = e + 1; if (w.empty()) continue; bool ok = false; for (const auto& p : kApt) if (w == p.id) { O.route.push_back({p.lat, p.lon}); ok = true; } if (!ok) { auto n = nums(w); if (n.size() == 2) O.route.push_back({n[0], n[1]}); else { std::fprintf(stderr, "unknown route point %s\n", w.c_str()); std::_Exit(2); } } } }},
        {"fl", [&](auto& s) { auto n = nums(s); if (n.size() == 1) O.fl = {{0, n[0]}}; else for (size_t i = 0; i + 1 < n.size(); i += 2) O.fl.push_back({n[i], n[i + 1]}); }},
        {"gs", [&](auto& s) { O.gs = atof(s.c_str()); }}, {"min", [&](auto& s) { O.minutes = atof(s.c_str()); }}, {"accel", [&](auto& s) { O.accel = atof(s.c_str()); }}, {"bias", [&](auto& s) { O.modelBias = atof(s.c_str()); }}, {"noise", [&](auto& s) { O.modelNoise = atof(s.c_str()); }}, {"runjump", [&](auto& s) { O.runJump = atof(s.c_str()); }}, {"stbias", [&](auto& s) { O.stBias = atof(s.c_str()); }}, {"xpreset", [&](auto& s) { O.xpReset = atof(s.c_str()); }}, {"xptemp", [&](auto& s) { O.xpTemp = atof(s.c_str()); }}, {"flaky", [&](auto& s) { O.flaky = atof(s.c_str()); }}, {"dl", [&](auto& s) { O.dlS = atof(s.c_str()); }}, {"seed", [&](auto& s) { O.seed = atoi(s.c_str()); }},
        {"low", [&](auto& s) { auto n = nums(s); n.resize(7); O.lows.push_back({n[0], n[1], n[2], n[3], n[4], n[5] > 0 ? n[5] : 300, n[6]}); }},
        {"down", [&](auto& s) { size_t c = s.find(':'); auto n = nums(s.substr(c + 1)); n.resize(2); O.wins.push_back({s.substr(0, c), n[0], n[1]}); }},
        {"bad", [&](auto& s) { size_t c = s.find(':'); O.badSt += s.substr(0, c) + " "; O.badBy = atof(s.c_str() + c + 1); }}, {"drop", [&](auto& s) { O.drop += s + " "; }}, {"cfg", [&](auto& s) { O.cfg += s + "\n"; }}, {"csv", [&](auto& s) { O.csv = s; }}, {"tele", [&](auto& s) { auto n = nums(s); O.teleportAt = n[0]; O.teleLat = n[1]; O.teleLon = n[2]; }}, {"empty", [&](auto&) { O.empty = true; }}, {"refresh", [&](auto& s) { O.refreshEvery = atof(s.c_str()); }}, {"lag", [&](auto& s) { g_lag = atof(s.c_str()); }}, {"maxjump", [&](auto& s) { g_maxJump = atof(s.c_str()); }}, {"maxoff", [&](auto& s) { g_maxOff = atof(s.c_str()); }}, {"oldtrk", [&](auto&) { g_fixTrk=false; }}, {"oldfl", [&](auto&) { g_fixFl=false; }}, {"warm", [&](auto& s) { O.warm=atof(s.c_str()); }}, {"epoch", [&](auto& s) { g_epoch=atof(s.c_str()); }}, {"rectemp", [&](auto&) { g_recT=true; }}, {"soft", [&](auto&) { g_soft=true; }}, {"nohold", [&](auto&) { g_hold=false; }}, {"nocvfix", [&](auto&) { g_cvfix=false; }}, {"v", [&](auto&) { O.verbose = true; }}};
    for (int i = 1; i < argc; ++i) { std::string a = argv[i]; const size_t q = a.find('='); auto it = H.find(a.substr(0, q)); if (it == H.end()) { std::fprintf(stderr, "unknown option %s\n", a.c_str()); return 2; } it->second(q == std::string::npos ? "" : a.substr(q + 1)); }
    if (O.route.size() < 2) { std::fprintf(stderr, "route=... needed\n"); return 2; }
    if (O.fl.empty()) O.fl = {{0, 350}};
    FILE* out = fdopen(dup(1), "w"); if (!O.verbose) { const char* ld = std::getenv("FLIGHT_LOGS"); const std::string lp = ld ? std::string(ld) + "/" + O.name + TAG + ".log" : std::string("/dev/null"); if (!std::freopen(lp.c_str(), "w", stdout)) return 3; }
    V0real = ((rawNow(CLOCK_REALTIME) / 1000000000LL) / 3600) * 3600 * 1000000000LL + O.seed * 420 * 1000000000LL; if (g_epoch>0) V0real=(long long)(g_epoch*3600)*1000000000LL + O.seed*420*1000000000LL; g_vclock = true;
    { FILE* f = std::fopen(hpath("WXPlane.cfg"), "w"); std::fprintf(f, "config_version = 32\nradar = 0\nupdate_check = 0\nworld_metars = 0\nrealistic_turbulence = 0\n%s", O.cfg.c_str()); std::fclose(f); }
    for (int k = 0; k < 13; ++k) g_T[k] = 15 - 0.0065f * std::min(11000.0f, kLv[k]);
    std::vector<double> leg{0}; for (size_t i = 1; i < O.route.size(); ++i) leg.push_back(leg.back() + wx::distNm(O.route[i - 1].first, O.route[i - 1].second, O.route[i].first, O.route[i].second));
    auto pos = [&](double nm) { size_t i = 1; while (i + 1 < leg.size() && nm > leg[i]) ++i; const double L = leg[i] - leg[i - 1]; return gc(O.route[i - 1], O.route[i], L > 0 ? std::min(1.0, (nm - leg[i - 1]) / L) : 0); };
    auto flAt = [&](double m) { double f = O.fl[0].second; for (size_t i = 0; i < O.fl.size(); ++i) if (m >= O.fl[i].first) f = O.fl[i].second; return f; };
    double pla=0,plo=0; float oldT[3][13]; double oldS[3]={0,0,0}; bool haveOld=false; double la = O.route[0].first, lo = O.route[0].second, h = 0; g_lat = la; g_lon = lo; g_loadingFlag = 0; double flNow = flAt(0);
    g_elev = zTrue(flNow, la, lo, 0); g_agl = (float)g_elev;
    char n[256], s[256], d[256]; XPluginStart(n, s, d); XPluginEnable();
    Track T[6]; T[3].fade = T[4].fade = T[5].fade = 30; Track R;
    FILE* cs = O.csv.empty() ? nullptr : std::fopen(O.csv.c_str(), "w"); if (cs) std::fprintf(cs, "min,lat,lon,fl,truth_slp,base_slp,rec_slp,mix_slp,true_shift_ft,base_shift_ft,rec_shift_ft,mix_shift_ft,records\n");
    const double warm = O.warm>0?O.warm:12; double nm = 0; double worstErr = 0, tErr = 0; int ticks = (int)(O.minutes * 60 / O.accel); double teleOff = -1; bool started = false; double err1 = 0, err2 = 0; size_t from = 0;
    double pz[3], pt = 0; bool have = false; double settle = warm;
    for (int t = 0; t < ticks; ++t) {
        V += (long long)1000000000; const double min = t / 60.0; h = hrs();
        if (O.teleportAt >= 0 && min >= O.teleportAt && teleOff < 0) { teleOff = min; settle = min + warm; from = 0; }
        if (started || min > 4) { started = true; nm += O.gs * O.accel / 3600; }
        auto p = pos(nm); if (teleOff >= 0) { p.first = O.teleLat + (p.first - O.route[0].first) * 0; p.second = O.teleLon + O.gs * (min - teleOff) / 60 / 60; p.second = std::remainder(p.second, 360.0); }
        pla=la; plo=lo; la = g_lat = p.first; lo = g_lon = p.second; g_gsMs = started ? O.gs*O.accel*0.514444 : 0; { const double dy=la-pla, dx=std::remainder(lo-plo,360.0)*std::cos(la*M_PI/180); if (std::hypot(dx,dy)>1e-7) { g_trk=std::atan2(dx,dy)*180/M_PI; if (g_trk<0) g_trk+=360; } }
        const double want = flAt(min); flNow += std::max(-0.3, std::min(0.3, want - flNow));   // 1800 fpm
        if (O.xpReset > 0 && t && t % (int)(O.xpReset * 60) == 0) g_baseSlp = 101325.0f;
        if (O.xpTemp > 0 && t && t % (int)(O.xpTemp * 60) == 0) for (int k = 0; k < 13; ++k) g_T[k] = 15 - 0.0065f * std::min(11000.0f, kLv[k]);
        if (O.refreshEvery > 0 && t && t % (int)(O.refreshEvery * 60) == 0) g_menuHandler(nullptr, (void*)(intptr_t)2);
        if (g_pendAt >= 0 && V.load() / 1e9 >= g_pendAt) { g_baseSlp = g_pendV; g_pendAt = -1; }
        if (have) g_elev = pz[0]; g_agl = (float)g_elev;
        g_cb(1, 1, t, nullptr); holdClock();
        double z[3], sl[3]; float mt[3][13]; for (int m = 0; m < 3; ++m) { sl[m] = slpX(la, lo, m); std::memcpy(mt[m],g_mixT,sizeof g_mixT); z[m] = zX(flNow, sl[m], mt[m]); }
        const double zt = zTrue(flNow, la, lo, h); static double lastFl = flNow;
        if (have) { const bool cnt = min > settle; const double dfl = flNow - lastFl; (void)dfl;
            static double lz[3], lt; // heights of the new level with the old weather: a climb itself is not a weather change
            for (int m = 0; m < 3; ++m) { double was = pz[m]; if (dfl != 0) { was = z[m]; if (g_fixFl && haveOld) { was = zX(flNow, oldS[m], oldT[m]); } } T[m].add((z[m] - was) / 0.3048, min, cnt); T[m + 3].add((z[m] - was) / 0.3048, min, cnt); } const double tw = dfl != 0 ? zt : pt; R.add((zt - tw) / 0.3048, min, cnt); (void)lz; (void)lt; if (cnt && !from) from = R.cum.size(); }
        if (min > settle) { const double e0 = std::fabs(sl[0] - truthP(la, lo, h)), e1 = std::fabs(sl[1] - truthP(la, lo, h)); err1 = std::max(err1, e0); err2 = std::max(err2, e1); if (e0 > worstErr) { worstErr = e0; tErr = min; } }
        for (int m = 0; m < 3; ++m) pz[m] = z[m]; pt = zt; have = true; std::memcpy(oldT,mt,sizeof oldT); for (int m=0;m<3;++m) oldS[m]=sl[m]; haveOld=true; lastFl = flNow;
        if (cs && t % 5 == 0) std::fprintf(cs, "%.2f,%.3f,%.3f,%.0f,%.2f,%.2f,%.2f,%.2f,%.0f,%.0f,%.0f,%.0f,%zu\n", min, la, lo, flNow, truthP(la, lo, h), sl[0], sl[1], sl[2], R.acc, T[0].acc, T[1].acc, T[2].acc, g_active.size());
    }
    const double endOff = std::fabs(slpX(la, lo, 1) - truthP(la, lo, h));
    g_ending = true; XPluginDisable(); XPluginStop();
    const char* nmz[3] = {"base", "records", "mixed"}; bool bad = false; double at;
    std::fprintf(out, "== %s%s: %.0f min, %.0f nm; %d METAR and %d model downloads, %d refused; real weather alone: 20 s %.0f ft, 1 min %.0f, 5 min %.0f ft\n", O.name.c_str(), TAG, O.minutes, nm, g_nMetar.load(), g_nModel.load(), g_nFail.load(), R.in(20, nullptr, from), R.in(60, nullptr, from), R.in(300, nullptr, from));
    for (int m = 0; m < 3; ++m) { const double s60 = T[m].in(60, &at, from); const bool f = T[m + 3].maxDev > 100 || T[m].maxStep > 150 || T[m].alert200; bad |= f;
        std::fprintf(out, "   %-8s largest jump %4.0f ft (min %.1f) | 20 s %4.0f | 1 min %4.0f ft (min %.0f) | 5 min %4.0f || autopilot off its level: %3.0f ft if sudden, %3.0f ft if faded 30 s (min %.0f); 200 ft alerts %d / %d%s\n", nmz[m], T[m].maxStep, T[m].tStep, T[m].in(20, nullptr, from), s60, at, T[m].in(300, nullptr, from), T[m].maxDev, T[m + 3].maxDev, T[m + 3].tDev, T[m].alert200, T[m + 3].alert200, f ? "  <<<" : ""); }
    std::fprintf(out, "   sea-level pressure off the truth: base %.1f hPa (min %.0f), records %.1f hPa; base writes %d, temperature writes %d, X-Plane fights %s, bug lines %d\n   RESULT %s %s\n", err1, tErr, err2, g_slpWrites, g_tWrites, g_logAll.find("6 times this flight") != std::string::npos ? "GAVE UP" : "ok", (int)(g_logAll.find("a bug in WXPlane") != std::string::npos), O.name.c_str(), bad ? "JUMPS" : "smooth");
    std::fflush(stdout); if (cs) std::fclose(cs);
    bool fail = g_offThreadXplm != 0;
    for (int m = 0; m < 3 && g_maxJump > 0; ++m) if (T[m].maxStep > g_maxJump || T[m].alert200) fail = true;
    if (g_maxOff > 0) { std::fprintf(out, "   at the end the records are %.1f hPa off\n", endOff); if (endOff > g_maxOff) fail = true; }
    if (fail) std::fprintf(out, "   FAILED\n");
    std::fflush(out); std::_Exit(fail ? 1 : 0);
}
