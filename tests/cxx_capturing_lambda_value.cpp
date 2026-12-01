/* Regression: a capturing lambda may be used as a value -- passed to a
 * function template and called through the forwarding parameter, or
 * stored in an auto variable and called later.  The lambda's capture
 * parameters are not user arguments at those call sites.  This is the
 * atomic_flag::wait shape: a [this, old] lambda handed to a
 * wait-until-changed helper. */
template<class Predicate>
void wait_until_changed(Predicate&& unchanged) noexcept {
    while (unchanged()) {
    }
}

struct flag {
    bool flag_ = false;
    bool test() const noexcept { return flag_; }
    void wait(bool old) const noexcept {
        wait_until_changed([this, old]() noexcept {
            return test() == old;
        });
    }
};

int stored_by_value() {
    int x = 0;
    auto lam = [x]() { return x; };
    return lam();
}

int stored_by_reference() {
    int x = 0;
    auto lam = [&x]() { x = 3; };
    lam();
    return x;
}

int main() {
    flag f;
    f.wait(true);
    return stored_by_value() + stored_by_reference();
}
