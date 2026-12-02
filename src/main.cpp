#include "lme/config.h"
#include "lme/persistence/file_market_data_sink.h"
#include "lme/receiver.h"

#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <string>

namespace {

volatile std::sig_atomic_t g_stop_requested   = 0;
volatile std::sig_atomic_t g_resync_requested = 0;

void handleStopSignal(int /*signo*/) {
    g_stop_requested = 1;
}

void handleSigUsr1(int /*signo*/) {
    g_resync_requested = 1;
}

} // namespace

int main(int argc, char* argv[]) {
    const std::string config_path = (argc > 1) ? argv[1] : "config/lme_receiver.yaml";

    struct sigaction sa_stop {};
    sa_stop.sa_handler = handleStopSignal;
    sigemptyset(&sa_stop.sa_mask);
    sa_stop.sa_flags = 0;
    ::sigaction(SIGINT, &sa_stop, nullptr);
    ::sigaction(SIGTERM, &sa_stop, nullptr);

    struct sigaction sa_usr1 {};
    sa_usr1.sa_handler = handleSigUsr1;
    sigemptyset(&sa_usr1.sa_mask);
    sa_usr1.sa_flags = 0;
    ::sigaction(SIGUSR1, &sa_usr1, nullptr);

    try {
        const lme::md::ReceiverConfig cfg = lme::md::loadReceiverConfig(config_path);
        lme::md::FileMarketDataSink sink(cfg);
        lme::md::LmeReceiver receiver(cfg, sink.makeCallbacks());
        sink.bindMetrics(&receiver.metrics());

        if (!sink.start()) {
            return EXIT_FAILURE;
        }
        if (!receiver.start()) {
            sink.stop();
            return EXIT_FAILURE;
        }

        struct timespec sleep_ts {};
        sleep_ts.tv_sec = 0;
        sleep_ts.tv_nsec = 20000000L; // 20 ms signal check cadence

        while (!g_stop_requested) {
            if (g_resync_requested) {
                g_resync_requested = 0;
                receiver.requestForceFullResync();
            }
            ::nanosleep(&sleep_ts, nullptr);
        }

        receiver.stop();
        sink.stop();
        return EXIT_SUCCESS;
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "Fatal error loading/running LME receiver (%s): %s\n",
                     config_path.c_str(), ex.what());
        return EXIT_FAILURE;
    }
}
