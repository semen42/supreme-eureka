// UG-404 Synth — андерграунд синтезатор с лоу-фай цепью в духе Roland SP-404
// Синт: 2 осциллятора (polyBLEP) + саб + шум -> SVF-фильтр -> ADSR, 8 голосов
// FX:   сэмплрейт/битность -> тёмный тон -> драйв -> пинг-понг тейп-дилэй -> винил
#include <juce_audio_utils/juce_audio_utils.h>
#include <cmath>

namespace
{
    constexpr float kPi = 3.14159265358979f;

    float polyBlep(float t, float dt)
    {
        if (t < dt)         { t /= dt;               return t + t - t * t - 1.0f; }
        if (t > 1.0f - dt)  { t = (t - 1.0f) / dt;   return t * t + t + t + 1.0f; }
        return 0.0f;
    }

    float osc(int wave, double& ph, double inc)
    {
        const float t = (float) ph, dt = (float) inc;
        float y;
        if (wave == 0)       { y = 2.0f * t - 1.0f; y -= polyBlep(t, dt); }
        else if (wave == 1)
        {
            y = t < 0.5f ? 1.0f : -1.0f;
            y += polyBlep(t, dt);
            float t2 = t + 0.5f; if (t2 >= 1.0f) t2 -= 1.0f;
            y -= polyBlep(t2, dt);
        }
        else                 { y = 4.0f * std::abs(t - 0.5f) - 1.0f; }
        ph += inc; if (ph >= 1.0) ph -= 1.0;
        return y;
    }

    struct SVF
    {
        float s1 = 0.0f, s2 = 0.0f;
        float lowpass(float x, float g, float R)
        {
            const float hp = (x - (2.0f * R + g) * s1 - s2) / (1.0f + 2.0f * R * g + g * g);
            const float bp = g * hp + s1;  s1 = g * hp + bp;
            const float lp = g * bp + s2;  s2 = g * bp + lp;
            return lp;
        }
    };

    struct Voice
    {
        juce::ADSR amp, flt;
        SVF svf;
        double ph1 = 0, ph2 = 0, ph3 = 0;
        int note = -1; float vel = 0.0f; bool held = false; unsigned age = 0;
    };

    struct P
    {
        int w1, w2;
        float detune, sub, noise, cutoff, res, envAmt;
    };
}

class UG404Processor : public juce::AudioProcessor
{
public:
    UG404Processor()
        : AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true)),
          apvts(*this, nullptr, "STATE", createLayout()) {}

    const juce::String getName() const override { return "UG-404 Synth"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override { return new juce::GenericAudioProcessorEditor(*this); }

    bool isBusesLayoutSupported(const BusesLayout& l) const override
    {
        return l.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void prepareToPlay(double sampleRate, int) override
    {
        sr = sampleRate;
        for (auto& v : voices) { v.amp.setSampleRate(sr); v.flt.setSampleRate(sr); v.amp.reset(); v.flt.reset(); }
        dSize = (int) (sr * 2.5) + 4;
        dBufL.assign((size_t) dSize, 0.0f);
        dBufR.assign((size_t) dSize, 0.0f);
        dW = 0; dSmooth = 0.3f * (float) sr;
        srPhase = 0; held = 0; toneState = 0; fbLpL = fbLpR = 0;
    }
    void releaseResources() override {}

    void processBlock(juce::AudioBuffer<float>& buf, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        const int n = buf.getNumSamples();
        buf.clear();

        auto get = [&](const char* id) { return apvts.getRawParameterValue(id)->load(); };

        P p { (int) get("wave1"), (int) get("wave2"), get("detune"), get("sub"), get("noise"),
              get("cutoff"), get("res"), get("envamt") };

        const juce::ADSR::Parameters ap { get("atk"), get("dec"), get("sus"), get("rel") };
        const juce::ADSR::Parameters fp { 0.005f, juce::jmax(0.02f, get("dec") * 1.5f), 0.0f, get("rel") };
        for (auto& v : voices) { v.amp.setParameters(ap); v.flt.setParameters(fp); }

        const float bits = get("bits"), srate = get("srate"), tone = get("tone");
        const float lofiMix = get("lofimix"), drive = get("drive"), vinyl = get("vinyl");
        const float dTarget = get("dtime") * 0.001f * (float) sr, dFb = get("dfb"), dMix = get("dmix");
        const float outGain = juce::Decibels::decibelsToGain(get("gain"));

        const float step = std::pow(2.0f, bits - 1.0f);
        const float toneA = 1.0f - std::exp(-2.0f * kPi * tone / (float) sr);
        const float k = 1.0f + drive * 8.0f, kNorm = 1.0f / std::tanh(k);
        const float fbA = 1.0f - std::exp(-2.0f * kPi * 2800.0f / (float) sr); // тёмный фидбэк как у ленты

        auto* L = buf.getWritePointer(0);
        auto* R = buf.getWritePointer(1);
        auto it = midi.begin();

        for (int s = 0; s < n; ++s)
        {
            while (it != midi.end() && (*it).samplePosition <= s)
            {
                handleMidi((*it).getMessage());
                ++it;
            }

            float mix = 0.0f;
            for (auto& v : voices)
                if (v.amp.isActive()) mix += renderVoice(v, p);
            mix *= 0.3f;

            // --- SP-404 lo-fi: sample-rate reduction + bit crush + тёмный тон
            srPhase += srate / (float) sr;
            if (srPhase >= 1.0f) { srPhase -= std::floor(srPhase); held = mix; }
            float lo = std::round(held * step) / step;
            toneState += toneA * (lo - toneState);
            float x = mix + (toneState - mix) * lofiMix;

            // --- драйв / "компрессия"
            x = std::tanh(x * k) * kNorm;

            // --- пинг-понг тейп-дилэй
            dSmooth += 0.0004f * (dTarget - dSmooth);
            const float dl = readDelay(dBufL, dSmooth);
            const float dr = readDelay(dBufR, dSmooth);
            fbLpL += fbA * (dr - fbLpL);
            fbLpR += fbA * (dl - fbLpR);
            dBufL[(size_t) dW] = std::tanh(x + fbLpL * dFb);
            dBufR[(size_t) dW] = std::tanh(fbLpR * dFb);
            if (++dW >= dSize) dW = 0;

            float outL = x + dl * dMix;
            float outR = x + dr * dMix;

            // --- винил: треск + шипение
            if (vinyl > 0.0f)
            {
                float c = 0.0f;
                if (rnd.nextFloat() < 0.0006f * vinyl)
                {
                    const float r = rnd.nextFloat();
                    c = (rnd.nextFloat() * 2.0f - 1.0f) * r * r * 0.6f * vinyl;
                }
                const float hiss = (rnd.nextFloat() * 2.0f - 1.0f) * 0.006f * vinyl;
                outL += c + hiss;
                outR += c * 0.7f + (rnd.nextFloat() * 2.0f - 1.0f) * 0.006f * vinyl;
            }

            L[s] = juce::jlimit(-1.0f, 1.0f, outL * outGain);
            R[s] = juce::jlimit(-1.0f, 1.0f, outR * outGain);
        }
    }

    void getStateInformation(juce::MemoryBlock& dest) override
    {
        if (auto xml = apvts.copyState().createXml()) copyXmlToBinary(*xml, dest);
    }
    void setStateInformation(const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary(data, size))
            if (xml->hasTagName(apvts.state.getType())) apvts.replaceState(juce::ValueTree::fromXml(*xml));
    }

private:
    void handleMidi(const juce::MidiMessage& m)
    {
        if (m.isNoteOn()) noteOn(m.getNoteNumber(), m.getFloatVelocity());
        else if (m.isNoteOff()) noteOff(m.getNoteNumber());
        else if (m.isAllNotesOff() || m.isAllSoundOff())
            for (auto& v : voices) { v.held = false; v.amp.noteOff(); v.flt.noteOff(); }
    }

    void noteOn(int note, float vel)
    {
        Voice* v = nullptr;
        for (auto& x : voices) if (!x.amp.isActive()) { v = &x; break; }
        if (v == nullptr)
        {
            v = &voices[0];
            for (auto& x : voices) if (x.age < v->age) v = &x;
        }
        v->note = note; v->vel = vel; v->held = true; v->age = ++counter;
        v->ph1 = rnd.nextFloat(); v->ph2 = rnd.nextFloat(); v->ph3 = 0.0;
        v->svf = {};
        v->amp.noteOn(); v->flt.noteOn();
    }

    void noteOff(int note)
    {
        for (auto& v : voices)
            if (v.held && v.note == note) { v.held = false; v.amp.noteOff(); v.flt.noteOff(); }
    }

    float renderVoice(Voice& v, const P& p)
    {
        const float a = v.amp.getNextSample();
        const float fe = v.flt.getNextSample();
        if (!v.amp.isActive()) return 0.0f;

        const double f = 440.0 * std::pow(2.0, (v.note - 69) / 12.0);
        const double i1 = f / sr;
        const double i2 = f * std::pow(2.0, p.detune / 1200.0) / sr;
        const double i3 = 0.5 * f / sr;

        float x = 0.5f * (osc(p.w1, v.ph1, i1) + osc(p.w2, v.ph2, i2));
        x += p.sub * std::sin(2.0f * kPi * (float) v.ph3);
        v.ph3 += i3; if (v.ph3 >= 1.0) v.ph3 -= 1.0;
        x += p.noise * (rnd.nextFloat() * 2.0f - 1.0f);

        float fc = p.cutoff * std::pow(2.0f, p.envAmt * fe * 4.0f);
        fc = juce::jlimit(20.0f, 0.45f * (float) sr, fc);
        const float g = std::tan(kPi * fc / (float) sr);
        const float R = 1.0f - 0.96f * p.res;
        x = v.svf.lowpass(x, g, R);

        return x * a * (0.3f + 0.7f * v.vel);
    }

    float readDelay(const std::vector<float>& b, float d) const
    {
        float rp = (float) dW - d;
        while (rp < 0.0f) rp += (float) dSize;
        const int i0 = (int) rp % dSize, i1 = (i0 + 1) % dSize;
        const float fr = rp - std::floor(rp);
        return b[(size_t) i0] * (1.0f - fr) + b[(size_t) i1] * fr;
    }

    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
    {
        using F = juce::AudioParameterFloat;
        using C = juce::AudioParameterChoice;
        using R = juce::NormalisableRange<float>;
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        const juce::StringArray waves { "Saw", "Square", "Triangle" };

        auto f = [&](const char* id, const char* name, R r, float def)
        { l.add(std::make_unique<F>(juce::ParameterID { id, 1 }, name, r, def)); };

        l.add(std::make_unique<C>(juce::ParameterID { "wave1", 1 }, "Osc1 Wave", waves, 0));
        l.add(std::make_unique<C>(juce::ParameterID { "wave2", 1 }, "Osc2 Wave", waves, 1));
        f("detune",  "Osc2 Detune (cents)", R(-50.0f, 50.0f, 0.1f), 9.0f);
        f("sub",     "Sub",           R(0.0f, 1.0f, 0.001f), 0.35f);
        f("noise",   "Noise",         R(0.0f, 0.5f, 0.001f), 0.02f);
        f("atk",     "Attack",        R(0.001f, 3.0f, 0.0f, 0.4f), 0.005f);
        f("dec",     "Decay",         R(0.01f, 3.0f, 0.0f, 0.4f), 0.35f);
        f("sus",     "Sustain",       R(0.0f, 1.0f, 0.001f), 0.5f);
        f("rel",     "Release",       R(0.01f, 5.0f, 0.0f, 0.4f), 0.25f);
        f("cutoff",  "Cutoff",        R(20.0f, 18000.0f, 0.0f, 0.3f), 1400.0f);
        f("res",     "Resonance",     R(0.0f, 1.0f, 0.001f), 0.3f);
        f("envamt",  "Filter Env",    R(-1.0f, 1.0f, 0.001f), 0.4f);
        f("bits",    "Bit Depth",     R(4.0f, 16.0f, 0.1f), 12.0f);
        f("srate",   "Sample Rate",   R(2000.0f, 48000.0f, 0.0f, 0.4f), 22000.0f);
        f("tone",    "Dark Tone (Hz)", R(800.0f, 16000.0f, 0.0f, 0.4f), 5500.0f);
        f("lofimix", "Lo-Fi Mix",     R(0.0f, 1.0f, 0.001f), 0.85f);
        f("drive",   "Drive",         R(0.0f, 1.0f, 0.001f), 0.4f);
        f("vinyl",   "Vinyl",         R(0.0f, 1.0f, 0.001f), 0.15f);
        f("dtime",   "Delay Time (ms)", R(30.0f, 1500.0f, 0.0f, 0.5f), 375.0f);
        f("dfb",     "Delay Feedback", R(0.0f, 0.95f, 0.001f), 0.45f);
        f("dmix",    "Delay Mix",     R(0.0f, 1.0f, 0.001f), 0.25f);
        f("gain",    "Output (dB)",   R(-24.0f, 6.0f, 0.1f), 0.0f);
        return l;
    }

    juce::AudioProcessorValueTreeState apvts;
    Voice voices[8];
    juce::Random rnd;
    unsigned counter = 0;
    double sr = 44100.0;

    float srPhase = 0, held = 0, toneState = 0, fbLpL = 0, fbLpR = 0, dSmooth = 0;
    std::vector<float> dBufL, dBufR;
    int dSize = 0, dW = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(UG404Processor)
};

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new UG404Processor(); }
