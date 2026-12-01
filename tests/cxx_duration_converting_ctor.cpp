/* Regression: a time_point built from a duration of a different
 * period goes through the duration converting constructor template;
 * system_clock::from_time_t returns time_point(seconds(t)) and the
 * converting constructor must be selectable and lowerable. */
template<long long N, long long D> struct ratio {
    static constexpr long long num = N;
    static constexpr long long den = D;
};

template<typename Rep, typename Period> struct duration {
    Rep rep_;
    constexpr duration() : rep_(0) {}
    constexpr duration(Rep r) : rep_(r) {}
    template<typename Rep2, typename Period2>
    constexpr duration(const duration<Rep2, Period2>& d)
        : rep_(static_cast<Rep>(d.count())) {}
    constexpr Rep count() const { return rep_; }
};

using seconds = duration<long long, ratio<1, 1>>;
using microseconds = duration<long long, ratio<1, 1000000>>;

template<typename Clock, typename Dur> struct time_point {
    Dur dur_;
    constexpr time_point() : dur_() {}
    constexpr time_point(const Dur& d) : dur_(d) {}
    Dur time_since_epoch() const { return dur_; }
};

struct system_clock {
    using rep = long long;
    using period = ratio<1, 1000000>;
    using duration = duration<rep, period>;
    using time_point = time_point<system_clock, duration>;
    static time_point from_time_t(long long t) noexcept {
        return time_point(seconds(t));
    }
};

int main() {
    auto tp = system_clock::from_time_t(5);
    return (int)tp.time_since_epoch().count();
}
