#include "DistrhoPlugin.hpp"
#include <jack/jack.h>
#include <jack/ringbuffer.h>
#include <cstring>
#include <string>
#include <mutex>
#include <vector>
#include <atomic>

START_NAMESPACE_DISTRHO

namespace {
    constexpr size_t MAX_LATENCY_BYTES = 256 * sizeof(float);

    struct ChannelPair {
        int id;
        std::atomic<bool> active;
        jack_port_t* portL;
        jack_port_t* portR;
        jack_ringbuffer_t* ringL;
        jack_ringbuffer_t* ringR;
    };

    std::mutex gJackMutex;
    jack_client_t* gClient = nullptr;
    std::vector<ChannelPair*> gChannels;
    int gNextId = 1;

    std::string makePortName(int id, const char* side)
    {
        return "in_" + std::to_string(id) + "_" + std::string(side);
    }

    int sharedJackCallback(jack_nframes_t nframes, void*)
    {
        const size_t bytes = nframes * sizeof(float);
        for (auto* ch : gChannels) {
            if (!ch->active.load(std::memory_order_relaxed)) continue;
            if (ch->portL && ch->ringL) {
                auto* inL = static_cast<const float*>(jack_port_get_buffer(ch->portL, nframes));
                if (jack_ringbuffer_write_space(ch->ringL) >= bytes)
                    jack_ringbuffer_write(ch->ringL, reinterpret_cast<const char*>(inL), bytes);
            }
            if (ch->portR && ch->ringR) {
                auto* inR = static_cast<const float*>(jack_port_get_buffer(ch->portR, nframes));
                if (jack_ringbuffer_write_space(ch->ringR) >= bytes)
                    jack_ringbuffer_write(ch->ringR, reinterpret_cast<const char*>(inR), bytes);
            }
        }
        return 0;
    }
}

class JackReceiver : public Plugin {
public:
    JackReceiver() : Plugin(0, 0, 0), channel(nullptr), drainOnActivate(false) {}

    ~JackReceiver() override
    {
        std::lock_guard<std::mutex> lock(gJackMutex);
        if (channel != nullptr) {
            channel->active.store(false);
            for (auto it = gChannels.begin(); it != gChannels.end(); ++it) {
                if (*it == channel) {
                    gChannels.erase(it);
                    break;
                }
            }
            if (gClient != nullptr) {
                if (channel->portL) jack_port_unregister(gClient, channel->portL);
                if (channel->portR) jack_port_unregister(gClient, channel->portR);
            }
            if (channel->ringL) jack_ringbuffer_free(channel->ringL);
            if (channel->ringR) jack_ringbuffer_free(channel->ringR);
            delete channel;
            channel = nullptr;
        }
        if (gChannels.empty() && gClient != nullptr) {
            jack_deactivate(gClient);
            jack_client_close(gClient);
            gClient = nullptr;
            gNextId = 1;
        }
    }

protected:
    const char* getLabel() const override { return "PipeWireAudioIn"; }
    const char* getDescription() const override { return "Receives stereo audio from PipeWire/JACK"; }
    const char* getMaker() const override { return "GraffesMusic"; }
    const char* getLicense() const override { return "GPLv3"; }
    uint32_t getVersion() const override { return d_version(1, 0, 0); }
    int64_t getUniqueId() const override { return d_cconst('P', 'W', 'I', 'N'); }

    void activate() override
    {
        std::lock_guard<std::mutex> lock(gJackMutex);
        if (channel != nullptr) {
            // Re-activating after a pause: keep the existing channel and ports.
            // Discard whatever stale audio accumulated while paused.
            drainOnActivate.store(true, std::memory_order_release);
            channel->active.store(true, std::memory_order_release);
            return;
        }

        if (gClient == nullptr) {
            gClient = jack_client_open("MuseScore-Audio-In",
                                       static_cast<jack_options_t>(JackNoStartServer | JackUseExactName),
                                       nullptr);
            if (gClient != nullptr) {
                jack_set_process_callback(gClient, sharedJackCallback, nullptr);
                jack_activate(gClient);
            }
        }

        if (gClient != nullptr) {
            auto* ch = new ChannelPair();
            ch->id = gNextId++;
            ch->active.store(true, std::memory_order_release);
            ch->ringL = jack_ringbuffer_create(8192 * sizeof(float));
            ch->ringR = jack_ringbuffer_create(8192 * sizeof(float));

            std::string nameL = makePortName(ch->id, "L");
            std::string nameR = makePortName(ch->id, "R");

            ch->portL = jack_port_register(gClient, nameL.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);
            ch->portR = jack_port_register(gClient, nameR.c_str(), JACK_DEFAULT_AUDIO_TYPE, JackPortIsInput, 0);

            gChannels.push_back(ch);
            channel = ch;
            drainOnActivate.store(true, std::memory_order_release);
        }
    }

    void deactivate() override
    {
        // Do NOT tear down the JACK client or ports here. MuseScore calls this
        // on every transport stop; keeping the node alive prevents PipeWire
        // from hiding the ports. Just stop consuming (we keep writing to the
        // ringbuffer in the callback; it will fill up and silently drop).
        if (channel != nullptr) {
            channel->active.store(false, std::memory_order_release);
        }
    }

    void run(const float**, float** outputs, uint32_t frames) override
    {
        float* outL = outputs[0];
        float* outR = outputs[1];
        const size_t bytesNeeded = frames * sizeof(float);

        if (drainOnActivate.load(std::memory_order_acquire)) {
            // First run after (re)activation: throw away stale audio.
            if (channel && channel->ringL) {
                size_t avail = jack_ringbuffer_read_space(channel->ringL);
                if (avail > 0) jack_ringbuffer_read_advance(channel->ringL, avail);
            }
            if (channel && channel->ringR) {
                size_t avail = jack_ringbuffer_read_space(channel->ringR);
                if (avail > 0) jack_ringbuffer_read_advance(channel->ringR, avail);
            }
            drainOnActivate.store(false, std::memory_order_release);
        }

        const size_t maxAllowed = bytesNeeded * 2 + MAX_LATENCY_BYTES;

        auto drain = [&](jack_ringbuffer_t* rb, float* out) {
            if (!rb) {
                std::memset(out, 0, bytesNeeded);
                return;
            }
            size_t avail = jack_ringbuffer_read_space(rb);
            if (avail > maxAllowed) {
                jack_ringbuffer_read_advance(rb, avail - bytesNeeded);
                avail = bytesNeeded;
            }
            if (avail >= bytesNeeded) {
                jack_ringbuffer_read(rb, reinterpret_cast<char*>(out), bytesNeeded);
            } else {
                std::memset(out, 0, bytesNeeded);
            }
        };

        drain(channel ? channel->ringL : nullptr, outL);
        drain(channel ? channel->ringR : nullptr, outR);
    }

private:
    ChannelPair* channel;
    std::atomic<bool> drainOnActivate;
    DISTRHO_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(JackReceiver)
};

Plugin* createPlugin() { return new JackReceiver(); }
END_NAMESPACE_DISTRHO
