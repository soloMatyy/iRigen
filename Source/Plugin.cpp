#include <JuceHeader.h>
#include <array>
#include <atomic>
#include <cmath>
#include <vector>

static const char* const fxNames[7] = { "Color", "Drive", "Crush", "Wide", "Motion", "Echo", "Space" };
static const char* const factoryNames[5] = { "Wide Vocal", "Broken Radio", "Ghost Adlib", "Worn Sample", "Cloud" };
static const int factory[5][7] = { {20,10,0,70,0,12,18}, {90,55,25,10,0,8,5}, {40,20,0,85,60,45,50},
                                   {60,35,60,30,25,10,20}, {25,0,0,75,30,35,80} };
static const char* const padNames[4] = { "Radio", "Underwater", "Stutter", "Tape Stop" };
static const char* const padIds[4] = { "radio", "underwater", "stutter", "tapestop" };
static const char* const speedIds[4] = { "radiospeed", "underwaterspeed", "stutterrate", "tapespeed" };
static juce::StringArray speedChoices (int i) {
    if (i == 2) return { "1/4", "1/8", "1/16", "1/32" };
    return { "Slow", "Medium", "Fast" };
}
static juce::String onId (int i) { return juce::String (fxNames[i]) + "On"; }

class Velour : public juce::AudioProcessor {
public:
    juce::AudioProcessorValueTreeState apvts;
    static constexpr int history = 96;
    std::array<std::atomic<float>, history> levels {};
    std::atomic<int> head { 0 };
    std::array<std::atomic<float>, 2048> scope {};
    std::atomic<int> scopePos { 0 };

    Velour() : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo())
                                                .withOutput ("Output", juce::AudioChannelSet::stereo())),
               apvts (*this, nullptr, "iRigen", layout()) {}

    static juce::AudioProcessorValueTreeState::ParameterLayout layout() {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        for (int i = 0; i < 7; ++i) {
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { fxNames[i], 1 }, fxNames[i],
                   juce::NormalisableRange<float> (0.0f, 100.0f, 1.0f), (float) factory[0][i]));
            l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { onId (i), 1 },
                   juce::String (fxNames[i]) + " On", true));
        }
        for (int i = 0; i < 4; ++i)
            l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { padIds[i], 1 }, padNames[i], false));
        for (int i = 0; i < 4; ++i)
            l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { speedIds[i], 1 },
                   juce::String (padNames[i]) + " Speed", speedChoices (i), i == 2 ? 2 : 1));
        return l;
    }
    void prepareToPlay (double s, int block) override {
        sr = s;
        for (int i = 0; i < 7; ++i) { amt[i].reset (s, 0.03); amt[i].setCurrentAndTargetValue (target (i)); }
        for (auto& c : filt) for (auto& f : c) f.reset();
        sideHP.reset(); sideHP.setCoefficients (juce::IIRCoefficients::makeHighPass (s, 250));
        for (auto& d : echo) d.assign ((size_t) (s * 2), 0.0f);
        for (auto& d : wide) d.assign ((size_t) (s * 0.05), 0.0f);
        epos = wpos = tick = 0; phase = wphase = 0; damp[0] = damp[1] = 0;
        wet.setSize (2, block); reverb.setSampleRate (s); reverb.reset();
        juce::Reverb::Parameters p; p.roomSize = 0.7f; p.damping = 0.6f; p.wetLevel = 0.33f; p.dryLevel = 0.0f; p.width = 1.0f;
        reverb.setParameters (p);
        for (int i = 0; i < 4; ++i) padLevel[i] = padOn (i) ? 1.0f : 0.0f;
        gateS = 1; lastCo = -1;
        for (auto& ch : padFilter) for (auto& f : ch) f.reset();
        for (auto& t : tape) t.assign ((size_t) (s * 4), 0.0f);
        twrite = 0; tread = 0; speed = 1; stopped = false; beat = 0;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& b) const override {
        return b.getMainOutputChannelSet() == juce::AudioChannelSet::stereo()
            && b.getMainInputChannelSet() == juce::AudioChannelSet::stereo();
    }
    float target (int i) const {
        const bool on = apvts.getRawParameterValue (onId (i))->load() > 0.5f;
        return on ? apvts.getRawParameterValue (fxNames[i])->load() * 0.01f : 0.0f;
    }
    bool padOn (int i) const { return apvts.getRawParameterValue (padIds[i])->load() > 0.5f; }
    // Performance pads: they act on the whole signal of the insert or bus
    void performance (juce::AudioBuffer<float>& buf, double bpm) {
        const int n = buf.getNumSamples(), size = (int) tape[0].size();
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
                if (pos->getIsPlaying())
                    if (auto q = pos->getPpqPosition()) beat = *q;
        int sp[4]; float target_[4], coef[4];
        static const double fade[3] = { 1.0, 0.25, 0.02 }, stopTime[3] = { 1.2, 0.45, 0.12 };
        for (int i = 0; i < 4; ++i) {
            sp[i] = (int) apvts.getRawParameterValue (speedIds[i])->load();
            target_[i] = padOn (i) ? 1.0f : 0.0f;
        }
        for (int i = 0; i < 2; ++i) coef[i] = (float) (1.0 - std::exp (-1.0 / (sr * fade[sp[i]] * 0.4)));
        coef[2] = coef[3] = (float) (1.0 - std::exp (-1.0 / (sr * 0.01)));
        const double rate = (double) (1 << sp[2]), brake = 1.0 / (sr * stopTime[sp[3]]);
        const bool stopNow = padOn (3);
        if (stopNow && ! stopped) { tread = twrite; speed = 1; }
        stopped = stopNow;
        using C = juce::IIRCoefficients;
        for (int s = 0; s < n; ++s) {
            for (int i = 0; i < 4; ++i) {
                padLevel[i] += coef[i] * (target_[i] - padLevel[i]);
                if (std::abs (target_[i] - padLevel[i]) < 0.0005f) padLevel[i] = target_[i];
            }
            const float rad = padLevel[0], und = padLevel[1], stu = padLevel[2], tp = padLevel[3];
            const bool filtering = rad > 0 || und > 0;
            if (filtering && s % 32 == 0) {
                const double open = juce::jmin (20000.0, sr * 0.45), radio = open * std::pow (3000.0 / open, (double) rad);
                const C hp = C::makeHighPass (sr, 10.0 + 690.0 * rad);
                const C lp = C::makeLowPass (sr, radio * std::pow (500.0 / radio, (double) und));
                for (auto& ch : padFilter) { ch[0].setCoefficients (hp); ch[1].setCoefficients (lp); }
            }
            gateS += coef[2] * 4.0f * ((std::fmod (beat * rate, 1.0) < 0.5 ? 1.0f : 0.0f) - gateS);
            speed += stopped ? -speed * brake : (1.0 - speed) / (sr * 0.08);
            const int i0 = (int) tread; const float fr = (float) (tread - i0);
            for (int ch = 0; ch < 2; ++ch) {
                auto* data = buf.getWritePointer (ch);
                float v = data[s];
                if (filtering) {
                    const float f = padFilter[ch][1].processSingleSampleRaw (padFilter[ch][0].processSingleSampleRaw (v));
                    v += juce::jmax (rad, und) * (f - v);
                }
                v *= 1 - stu * (1 - gateS);
                tape[ch][(size_t) twrite] = v;
                if (tp > 0) {
                    const float slow = tape[ch][(size_t) i0] * (1 - fr) + tape[ch][(size_t) ((i0 + 1) % size)] * fr;
                    v += tp * (slow * (float) juce::jmin (1.0, speed * 4.0) - v);
                }
                data[s] = v;
            }
            twrite = (twrite + 1) % size;
            tread += speed; if (tread >= size) tread -= size;
            beat += bpm / 60.0 / sr;
        }
    }
    // Audio comes straight from the mixer insert the plugin is loaded on
    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&) override {
        juce::ScopedNoDenormals noDenormals;
        const int n = buf.getNumSamples();
        for (int i = 0; i < 7; ++i) amt[i].setTargetValue (target (i));
        double bpm = 120;
        if (auto* ph = getPlayHead())
            if (auto pos = ph->getPosition())
                if (auto b = pos->getBpm()) bpm = *b;
        const int esize = (int) echo[0].size(), wsize = (int) wide[0].size();
        const int delay = juce::jlimit (1, esize - 1, (int) (sr * 30.0 / juce::jmax (20.0, bpm)));
        wet.setSize (2, n, false, false, true);
        auto* l = buf.getWritePointer (0); auto* r = buf.getWritePointer (1);
        using C = juce::IIRCoefficients;
        float peak = 0;
        for (int s = 0; s < n; ++s) {
            float a[7];
            for (int i = 0; i < 7; ++i) a[i] = amt[i].getNextValue();
            const float co = a[0], dr = a[1], cr = a[2], wi = a[3], mo = a[4], ec = a[5];
            phase += 0.4 / sr; phase -= std::floor (phase);
            wphase += 0.27 / sr; wphase -= std::floor (wphase);
            if (tick++ % 32 == 0) {
                const double top = sr * 0.45;
                if (std::abs (co - lastCo) > 0.0005f) {
                    lastCo = co;
                    const C hp = C::makeHighPass (sr, 20 + 220 * co);
                    const C lp = C::makeLowPass (sr, juce::jmin (top, 20000.0 * std::pow (0.35, (double) co)));
                    const C mid = C::makePeakFilter (sr, 1800, 0.8, juce::Decibels::decibelsToGain (3.5f * co));
                    for (auto& f : filt) { f[0].setCoefficients (hp); f[1].setCoefficients (lp); f[2].setCoefficients (mid); }
                }
                if (mo > 0.001f) {
                    const C mot = C::makeLowPass (sr, juce::jlimit (200.0, top, 20000.0 - 13000.0 * mo + 800.0 * mo * std::sin (juce::MathConstants<double>::twoPi * phase)));
                    for (auto& f : filt) f[3].setCoefficients (mot);
                }
            }
            float x[2] = { l[s], r[s] };
            const float k = 1 + 3 * dr, q = std::pow (2.0f, 12 - 6 * cr);
            for (int c = 0; c < 2; ++c) {
                float v = x[c];
                if (co > 0.001f) for (int f = 0; f < 3; ++f) v = filt[c][f].processSingleSampleRaw (v);
                v = v * (1 - 0.7f * dr) + std::tanh (k * v) / k * 0.7f * dr;
                if (cr > 0.001f) v = std::round (v * q) / q;
                if (mo > 0.001f) v = filt[c][3].processSingleSampleRaw (v);
                x[c] = v;
            }
            const float mono = 0.5f * (x[0] + x[1]);
            // Wide: two modulated short delays, high-passed, panned left and right
            const float side = sideHP.processSingleSampleRaw (mono);
            float w[2];
            for (int c = 0; c < 2; ++c) {
                wide[c][(size_t) wpos] = side;
                const double d = sr * ((c == 0 ? 0.013 : 0.021) + 0.0025 * std::sin (juce::MathConstants<double>::twoPi * (wphase + 0.37 * c)));
                double rd = wpos - d; if (rd < 0) rd += wsize;
                const int i0 = (int) rd; const float fr = (float) (rd - i0);
                w[c] = wide[c][(size_t) (i0 % wsize)] * (1 - fr) + wide[c][(size_t) ((i0 + 1) % wsize)] * fr;
            }
            wpos = (wpos + 1) % wsize;
            // Echo: tempo-synced 1/8 ping-pong
            const int rd = (epos - delay + esize) % esize;
            const float e0 = echo[0][(size_t) rd], e1 = echo[1][(size_t) rd];
            damp[0] += 0.35f * (e0 - damp[0]); damp[1] += 0.35f * (e1 - damp[1]);
            echo[0][(size_t) epos] = mono + damp[1] * 0.28f;
            echo[1][(size_t) epos] = damp[0] * 0.28f;
            epos = (epos + 1) % esize;
            wet.setSample (0, s, mono); wet.setSample (1, s, mono);
            l[s] = x[0] + 0.5f * wi * w[0] + 0.38f * ec * damp[0];
            r[s] = x[1] + 0.5f * wi * w[1] + 0.38f * ec * damp[1];
        }
        const float space = amt[6].getCurrentValue() * 0.28f;
        const bool reverbOn = space > 0 || lastSpace > 0;
        if (reverbOn) reverb.processStereo (wet.getWritePointer (0), wet.getWritePointer (1), n);
        else wet.clear();
        buf.addFromWithRamp (0, 0, wet.getReadPointer (0), n, lastSpace, space);
        buf.addFromWithRamp (1, 0, wet.getReadPointer (1), n, lastSpace, space);
        lastSpace = space;
        performance (buf, bpm);
        int sw = scopePos.load (std::memory_order_relaxed);
        for (int s = 0; s < n; ++s) {
            scope[(size_t) sw].store (0.5f * (l[s] + r[s]), std::memory_order_relaxed);
            sw = (sw + 1) & 2047;
        }
        scopePos.store (sw);
        peak = buf.getMagnitude (0, n);
        const int h = head.load();
        levels[(size_t) h].store (peak);
        head.store ((h + 1) % history);
    }
    void setParam (const juce::String& id, float value) {
        if (auto* p = apvts.getParameter (id)) {
            p->beginChangeGesture(); p->setValueNotifyingHost (p->convertTo0to1 (value)); p->endChangeGesture();
        }
    }
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "iRigen"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 4.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& d) override {
        if (auto xml = apvts.copyState().createXml()) copyXmlToBinary (*xml, d);
    }
    void setStateInformation (const void* d, int s) override {
        if (auto xml = getXmlFromBinary (d, s)) apvts.replaceState (juce::ValueTree::fromXml (*xml));
    }
private:
    double sr = 44100, phase = 0, wphase = 0;
    juce::SmoothedValue<float> amt[7];
    juce::IIRFilter filt[2][4], sideHP;
    std::vector<float> echo[2], wide[2];
    int epos = 0, wpos = 0, tick = 0;
    float damp[2] {}, lastSpace = 0;
    juce::AudioBuffer<float> wet;
    juce::Reverb reverb;
    float padLevel[4] {}, gateS = 1, lastCo = -1;
    juce::IIRFilter padFilter[2][2];
    std::vector<float> tape[2];
    int twrite = 0;
    double tread = 0, speed = 1, beat = 0;
    bool stopped = false;
};

struct Look : juce::LookAndFeel_V4 {
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float a0, float a1, juce::Slider& s) override {
        const float cx = x + w * 0.5f, cy = y + h * 0.5f, r = juce::jmin (w, h) * 0.5f - 6;
        const auto accent = s.findColour (juce::Slider::rotarySliderFillColourId);
        juce::Path track, value;
        track.addCentredArc (cx, cy, r, r, 0, a0, a1, true);
        value.addCentredArc (cx, cy, r, r, 0, a0, a0 + pos * (a1 - a0), true);
        g.setColour (juce::Colours::white.withAlpha (0.11f)); g.strokePath (track, juce::PathStrokeType (7.0f));
        g.setColour (accent); g.strokePath (value, juce::PathStrokeType (7.0f));
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff3a3348), cx - r * 0.4f, cy - r * 0.5f, juce::Colour (0xff100c18), cx + r, cy + r, true));
        g.fillEllipse (cx - r + 7, cy - r + 7, 2 * r - 14, 2 * r - 14);
        g.setColour (juce::Colours::white); g.setFont (juce::FontOptions (15.0f, juce::Font::bold));
        g.drawText (juce::String (juce::roundToInt (s.getValue())) + "%", x, y, w, h, juce::Justification::centred);
    }
};

// Right-click a knob to type the percentage
struct Knob : juce::Slider {
    juce::TextEditor box;
    Knob() {
        setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag); setTextBoxStyle (juce::Slider::NoTextBox, true, 0, 0);
        addChildComponent (box); box.setJustification (juce::Justification::centred); box.setInputRestrictions (3, "0123456789");
        box.onReturnKey = [this] { commit(); }; box.onFocusLost = [this] { commit(); };
        box.onEscapeKey = [this] { box.setVisible (false); };
    }
    void commit() {
        if (! box.isVisible()) return;
        const auto t = box.getText(); box.setVisible (false);
        if (t.isNotEmpty()) setValue (t.getDoubleValue(), juce::sendNotificationSync);
    }
    void mouseDown (const juce::MouseEvent& e) override {
        if (! e.mods.isPopupMenu()) { juce::Slider::mouseDown (e); return; }
        box.setBounds (getLocalBounds().withSizeKeepingCentre (48, 24)); box.setText (juce::String (juce::roundToInt (getValue())), false);
        box.setVisible (true); box.grabKeyboardFocus(); box.selectAll();
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::Slider::mouseDrag (e); }
};

struct Panel : juce::Component, juce::Timer {
    using APVTS = juce::AudioProcessorValueTreeState;
    Velour& proc;
    Look look;
    std::array<Knob, 7> knobs;
    std::array<juce::TextButton, 7> chain;
    std::array<juce::TextButton, 4> pads, cards;
    std::array<juce::ComboBox, 4> speeds;
    std::array<std::unique_ptr<APVTS::SliderAttachment>, 7> sa;
    std::array<std::unique_ptr<APVTS::ButtonAttachment>, 7> ca;
    std::array<std::unique_ptr<APVTS::ButtonAttachment>, 4> pa;
    std::array<std::unique_ptr<APVTS::ComboBoxAttachment>, 4> va;
    juce::ComboBox presets;
    juce::TextEditor name;
    juce::TextButton save { "Save preset" }, prev { "<" }, next { ">" }, tabFx { "FX" }, tabThemes { "Themes" };
    juce::Colour bg, accent;
    juce::File folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("iRigen/Presets");
    juce::Array<juce::File> files;
    bool themesOpen = false, dragging = false;
    float t = 0, spin = 0, energy = 0;
    std::array<float, 48> bars {};
    std::array<float, 1024> wave {};

    juce::Typeface::Ptr gothic = juce::Typeface::createSystemTypefaceFor (BinaryData::TitanOneRegular_ttf,
                                                                          BinaryData::TitanOneRegular_ttfSize);
    juce::Image logo;
    juce::Colour logoColour;
    void buildLogo() {
        constexpr int W = 720, H = 250;
        juce::GlyphArrangement text;
        text.addLineOfText (juce::Font (juce::FontOptions (gothic).withHeight (170.0f)), "iRigen", 0.0f, 0.0f);
        juce::Path path; text.createPath (path);
        const auto bb = path.getBounds();
        path.applyTransform (juce::AffineTransform::translation (W * 0.5f - bb.getCentreX(), H * 0.46f - bb.getCentreY()));
        path.applyTransform (juce::AffineTransform::shear (-0.18f, 0.0f).followedBy (juce::AffineTransform::translation (0.18f * H * 0.46f, 0.0f)));
        juce::Image mask (juce::Image::ARGB, W, H, true);
        { juce::Graphics m (mask); m.setColour (juce::Colours::white); m.fillPath (path); }
        std::vector<float> d (W * H, 0.0f), z (W * H, 0.0f);
        for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
            if (mask.getPixelAt (x, y).getAlpha() > 127) d[(size_t) (y * W + x)] = 1.0e4f;
        auto relax = [&d] (int i, int j, float cost) { d[(size_t) i] = juce::jmin (d[(size_t) i], d[(size_t) j] + cost); };
        for (int y = 1; y < H - 1; ++y) for (int x = 1; x < W - 1; ++x) {
            const int i = y * W + x; relax (i, i - 1, 1); relax (i, i - W, 1); relax (i, i - W - 1, 1.41f); relax (i, i - W + 1, 1.41f); }
        for (int y = H - 2; y > 0; --y) for (int x = W - 2; x > 0; --x) {
            const int i = y * W + x; relax (i, i + 1, 1); relax (i, i + W, 1); relax (i, i + W + 1, 1.41f); relax (i, i + W - 1, 1.41f); }
        for (size_t i = 0; i < z.size(); ++i) { const float t = juce::jmin (d[i], 10.0f) / 10.0f; z[i] = 10.0f * std::sqrt (t * (2 - t)); }
        for (int k = 0; k < 3; ++k) { auto s = z;
            for (size_t i = W + 1; i + W + 1 < z.size(); ++i) z[i] = (s[i] * 4 + s[i - 1] + s[i + 1] + s[i - W] + s[i + W]) / 8; }
        logo = juce::Image (juce::Image::ARGB, W, H, true);
        juce::Graphics g (logo);
        for (int k = 18; k > 0; --k) {
            g.setColour (accent.withMultipliedBrightness (0.12f + 0.42f * (1.0f - (float) k / 18.0f)));
            g.fillPath (path, juce::AffineTransform::translation (0.45f * (float) k, (float) k));
        }
        juce::Image face (juce::Image::ARGB, W, H, true);
        const float pos[8] = { 0, .18f, .32f, .47f, .53f, .62f, .82f, 1 }, val[8] = { .15f, 1, 2, .2f, 2, 1, .45f, 1.6f };
        for (int y = 1; y < H - 1; ++y) for (int x = 1; x < W - 1; ++x) {
            const auto a = mask.getPixelAt (x, y).getAlpha();
            if (a == 0) continue;
            const size_t i = (size_t) (y * W + x);
            float nx = (z[i - 1] - z[i + 1]) * 0.8f, ny = (z[i - W] - z[i + W]) * 0.8f;
            const float len = std::sqrt (nx * nx + ny * ny + 1); nx /= len; ny /= len; const float nz = 1 / len;
            const float v = juce::jlimit (0.0f, 0.999f, 0.5f + ny * nz * 0.9f + ((float) y / H - 0.5f) * 0.55f + nx * 0.18f);
            int k = 1; while (pos[k] < v) ++k;
            const float s = val[k - 1] + (val[k] - val[k - 1]) * (v - pos[k - 1]) / (pos[k] - pos[k - 1]);
            auto colour = s <= 1 ? accent.withMultipliedBrightness (s) : accent.interpolatedWith (juce::Colours::white, s - 1);
            const float spec = std::pow (juce::jmax (0.0f, (-0.3f * nx - 0.5f * ny + 1.6f * nz) / 1.7f), 50.0f);
            face.setPixelAt (x, y, colour.interpolatedWith (juce::Colours::white, juce::jmin (1.0f, spec)).withAlpha (a));
        }
        g.drawImageAt (face, 0, 0);
        logoColour = accent;
    }
    static juce::uint32 colourOf (int theme, int which) {
        static const juce::uint32 c[4][2] = { {0xff0d0914, 0xffb46cff}, {0xff07121a, 0xff5fd4ff}, {0xff140808, 0xffff6a4d}, {0xff0a1006, 0xffb6ff3b} };
        return c[theme][which];
    }
    static juce::Rectangle<int> screen() { return { 14, 14, 600, 320 }; }
    static juce::Rectangle<int> side()   { return { 624, 14, 222, 320 }; }
    static juce::Rectangle<int> planet() { return { 624, 14, 222, 168 }; }

    explicit Panel (Velour& p) : proc (p) {
        setLookAndFeel (&look); setOpaque (true);
        for (int i = 0; i < 7; ++i) {
            const auto n = (size_t) i;
            addAndMakeVisible (knobs[n]);
            sa[n] = std::make_unique<APVTS::SliderAttachment> (p.apvts, fxNames[i], knobs[n]);
            chain[n].setButtonText (fxNames[i]); chain[n].setClickingTogglesState (true); addAndMakeVisible (chain[n]);
            ca[n] = std::make_unique<APVTS::ButtonAttachment> (p.apvts, onId (i), chain[n]);
        }
        for (int i = 0; i < 4; ++i) {
            const auto n = (size_t) i;
            pads[n].setButtonText (padNames[i]); pads[n].setClickingTogglesState (true); addAndMakeVisible (pads[n]);
            pa[n] = std::make_unique<APVTS::ButtonAttachment> (p.apvts, padIds[i], pads[n]);
            speeds[n].addItemList (speedChoices (i), 1); addAndMakeVisible (speeds[n]);
            va[n] = std::make_unique<APVTS::ComboBoxAttachment> (p.apvts, speedIds[i], speeds[n]);
            cards[n].setButtonText (juce::StringArray { "Violet", "Ice", "Ember", "Acid" }[i]); addChildComponent (cards[n]);
            cards[n].onClick = [this, i] { theme (i); };
        }
        for (auto* c : std::initializer_list<juce::Component*> { &presets, &prev, &next, &name, &save, &tabFx, &tabThemes }) addAndMakeVisible (*c);
        presets.setTextWhenNothingSelected ("Presets");
        name.setTextToShowWhenEmpty ("New preset name", juce::Colours::grey);
        refresh();
        presets.onChange = [this] { load (presets.getSelectedId()); };
        prev.onClick = [this] { step (-1); }; next.onClick = [this] { step (1); };
        save.onClick = [this] {
            const auto n = juce::File::createLegalFileName (name.getText().trim());
            if (n.isEmpty()) return;
            folder.createDirectory();
            if (auto xml = proc.apvts.copyState().createXml()) xml->writeTo (folder.getChildFile (n + ".xml"));
            refresh(); presets.setText (n, juce::dontSendNotification);
        };
        tabFx.onClick = [this] { showThemes (false); }; tabThemes.onClick = [this] { showThemes (true); };
        theme (juce::jlimit (0, 3, (int) p.apvts.state.getProperty ("theme", 0)));
        startTimerHz (30);
    }
    ~Panel() override { setLookAndFeel (nullptr); }
    void showThemes (bool show) {
        themesOpen = show;
        for (auto& k : knobs) k.setVisible (! show);
        for (auto& c : cards) c.setVisible (show);
        name.setVisible (! show); save.setVisible (! show);
        tabFx.setToggleState (! show, juce::dontSendNotification); tabThemes.setToggleState (show, juce::dontSendNotification);
        repaint();
    }
    void refresh() {
        presets.clear (juce::dontSendNotification);
        for (int i = 0; i < 5; ++i) presets.addItem (factoryNames[i], i + 1);
        files = folder.findChildFiles (juce::File::findFiles, false, "*.xml");
        for (int i = 0; i < files.size(); ++i) presets.addItem (files[i].getFileNameWithoutExtension(), 100 + i);
    }
    void step (int d) {
        const int n = presets.getNumItems();
        presets.setSelectedItemIndex ((juce::jmax (0, presets.getSelectedItemIndex()) + d + n) % n);
    }
    void load (int id) {
        if (id >= 1 && id <= 5) {
            for (int i = 0; i < 7; ++i) { proc.setParam (fxNames[i], (float) factory[id - 1][i]); proc.setParam (onId (i), 1.0f); }
        } else if (id >= 100) {
            if (auto xml = juce::parseXML (files[id - 100]))
                for (auto* e : xml->getChildWithTagNameIterator ("PARAM"))
                    proc.setParam (e->getStringAttribute ("id"), (float) e->getDoubleAttribute ("value"));
        }
    }
    void theme (int n) {
        bg = juce::Colour (colourOf (n, 0)); accent = juce::Colour (colourOf (n, 1));
        proc.apvts.state.setProperty ("theme", n, nullptr);
        look.setColour (juce::Slider::rotarySliderFillColourId, accent);
        look.setColour (juce::ComboBox::backgroundColourId, bg);
        look.setColour (juce::ComboBox::outlineColourId, accent);
        look.setColour (juce::TextEditor::backgroundColourId, bg);
        look.setColour (juce::TextButton::buttonColourId, bg.brighter (0.15f));
        look.setColour (juce::TextButton::buttonOnColourId, accent);
        look.setColour (juce::TextButton::textColourOnId, juce::Colours::black);
        look.setColour (juce::PopupMenu::backgroundColourId, bg);
        sendLookAndFeelChange(); repaint();
    }
    void mouseDown (const juce::MouseEvent& e) override {
        if (! planet().toFloat().contains (e.position)) return;
        dragging = true; gesture (true); moveTo (e.position);
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (dragging) moveTo (e.position); }
    void mouseUp (const juce::MouseEvent&) override { if (dragging) { gesture (false); dragging = false; } }
    void gesture (bool begin) {
        for (int i = 5; i < 7; ++i)
            for (auto id : { juce::String (fxNames[i]), onId (i) })
                if (auto* p = proc.apvts.getParameter (id)) { if (begin) p->beginChangeGesture(); else p->endChangeGesture(); }
    }
    void moveTo (juce::Point<float> at) {
        const auto r = planet().toFloat();
        const float v[2] = { (at.x - r.getX()) / r.getWidth(), 1.0f - (at.y - r.getY()) / r.getHeight() };
        for (int k = 0; k < 2; ++k) {
            proc.apvts.getParameter (onId (5 + k))->setValueNotifyingHost (1.0f);
            proc.apvts.getParameter (fxNames[5 + k])->setValueNotifyingHost (juce::jlimit (0.0f, 1.0f, v[k]));
        }
    }
    // Spectrum (Goertzel) and waveform from the plugin output
    void timerCallback() override {
        const int w = proc.scopePos.load();
        float peak = 0;
        for (int i = 0; i < 1024; ++i) {
            wave[(size_t) i] = proc.scope[(size_t) ((w + 1024 + i) & 2047)].load (std::memory_order_relaxed);
            peak = juce::jmax (peak, std::abs (wave[(size_t) i]));
        }
        const double sr = juce::jmax (22050.0, proc.getSampleRate());
        for (int b = 0; b < 48; ++b) {
            const float k = (float) (2.0 * std::cos (juce::MathConstants<double>::twoPi * 60.0 * std::pow (200.0, b / 47.0) / sr));
            float s1 = 0, s2 = 0;
            for (float x : wave) { const float s0 = x + k * s1 - s2; s2 = s1; s1 = s0; }
            const float mag = std::sqrt (juce::jmax (0.0f, s1 * s1 + s2 * s2 - k * s1 * s2)) / 256.0f;
            bars[(size_t) b] = juce::jmax (juce::jmin (1.0f, std::sqrt (mag)), bars[(size_t) b] * 0.85f);
        }
        t += 0.033f;
        energy += (juce::jmin (1.0f, peak) - energy) * 0.25f;
        spin += 0.012f + energy * 0.08f;
        repaint (screen()); repaint (side());
    }
    void drawScreen (juce::Graphics& g) {
        const auto s = screen().toFloat();
        g.setGradientFill (juce::ColourGradient (accent.withMultipliedBrightness (0.5f), s.getCentreX(), s.getCentreY(), juce::Colour (0xff07040c), s.getX(), s.getY(), true));
        g.fillRoundedRectangle (s, 18.0f);
        const float mid = 260.0f, bw = 580.0f / 48.0f;
        for (int b = 0; b < 48; ++b) {
            const float v = bars[(size_t) b], h = juce::jmax (2.0f, v * 62.0f);
            g.setColour (accent.withAlpha (0.25f + 0.6f * v));
            g.fillRect (24.0f + b * bw + 2.0f, mid - h, bw - 4.0f, h * 2);
        }
        for (int line = 0; line < 3; ++line) {
            juce::Path p;
            for (int x = 0; x <= 580; x += 5) {
                const float u = x / 580.0f;
                const float idle = (1.0f - energy) * 0.07f * std::sin (u * 14 + t * 2 + line * 2);
                const float v = wave[(size_t) ((int) (u * 700) + line * 110)] * (1.5f - 0.5f * line) + idle;
                const float y = mid + juce::jlimit (-1.0f, 1.0f, v) * 64.0f * std::sin (juce::MathConstants<float>::pi * u);
                if (x == 0) p.startNewSubPath (24.0f, y); else p.lineTo (24.0f + x, y);
            }
            g.setColour (accent.withAlpha (0.25f)); g.strokePath (p, juce::PathStrokeType (6.0f - line));
            g.setColour (line == 0 ? juce::Colours::white : accent); g.strokePath (p, juce::PathStrokeType (2.0f - 0.5f * line));
        }
        if (logo.isNull() || logoColour != accent) buildLogo();
        const auto tr = juce::AffineTransform::translation (-360.0f, -125.0f)
                            .scaled (0.6f * (1.0f + 0.04f * std::sin (t * 1.3f)), 0.6f)
                            .sheared (0.05f * std::sin (t * 0.9f), 0.0f)
                            .translated (314.0f, 90.0f + 3.0f * std::sin (t * 1.7f));
        g.setOpacity (1.0f);
        g.drawImageTransformed (logo, tr);
        juce::Graphics::ScopedSaveState save_ (g);
        g.reduceClipRegion (logo, tr);
        const float sx = 40.0f + std::fmod (t * 180.0f, 700.0f);
        juce::ColourGradient shine (juce::Colours::transparentWhite, sx, 0.0f, juce::Colours::transparentWhite, sx + 70.0f, 25.0f, false);
        shine.addColour (0.5, juce::Colours::white.withAlpha (0.65f));
        g.setGradientFill (shine); g.fillRect (screen());
    }
    void drawSide (juce::Graphics& g) {
        g.setColour (juce::Colours::black); g.fillRoundedRectangle (side().toFloat(), 18.0f);
        const float cx = 735.0f, cy = 98.0f, R = 48.0f, ca_ = std::cos (spin), sn = std::sin (spin);
        g.setColour (accent.withAlpha (0.12f + 0.2f * energy)); g.fillEllipse (cx - R * 1.5f, cy - R * 1.5f, R * 3, R * 3);
        for (int i = 0; i < 260; ++i) {
            const float y = 1.0f - 2.0f * (i + 0.5f) / 260.0f, r = std::sqrt (1.0f - y * y), a = i * 2.39996f;
            const float x = std::cos (a) * r, z = std::sin (a) * r;
            const float w = 1.0f + std::sin (x * 4 + t * 2) * std::sin (y * 5 + t * 1.4f) * (0.1f + energy * 0.5f);
            const float X = (x * ca_ + z * sn) * w, Z = (z * ca_ - x * sn) * w, s = 1.8f / (1.9f - Z * 0.55f), d = 2.0f + s;
            g.setColour (accent.withAlpha (juce::jlimit (0.15f, 1.0f, 0.25f + 0.75f * (Z + 1.3f) / 2.6f)));
            g.fillRect (cx + X * R * s - d / 2, cy + y * w * R * s - d / 2, d, d);
        }
        for (int k = 0; k < 2; ++k) {
            juce::Path ring;
            const float rx = R * (1.5f + k * 0.2f + energy * 0.3f), ry = R * (0.36f + k * 0.1f);
            ring.addEllipse (cx - rx, cy - ry, rx * 2, ry * 2);
            ring.applyTransform (juce::AffineTransform::rotation (std::sin (t * 0.6f + k * 2) * 0.55f, cx, cy));
            g.setColour (accent.withAlpha (0.25f)); g.strokePath (ring, juce::PathStrokeType (5.0f));
            g.setColour (accent.brighter (0.4f)); g.strokePath (ring, juce::PathStrokeType (1.3f));
        }
        const float echo = proc.apvts.getRawParameterValue ("Echo")->load() * 0.01f,
                    space = proc.apvts.getRawParameterValue ("Space")->load() * 0.01f;
        g.setColour (juce::Colours::white);
        g.fillEllipse (630.0f + 210.0f * echo - 5, 176.0f - 156.0f * space - 5, 10, 10);
    }
    void paint (juce::Graphics& g) override {
        g.setGradientFill (juce::ColourGradient (juce::Colour (0xff2b2733), 0, 0, juce::Colour (0xff09080d), 400, 500, false));
        g.fillAll();
        const auto clip = g.getClipBounds();
        if (clip.intersects (screen())) drawScreen (g);
        if (clip.intersects (side())) drawSide (g);
        if (clip.getBottom() <= 340) return;
        g.setColour (juce::Colours::white); g.setFont (juce::FontOptions (13.0f));
        for (int i = 0; i < 4; ++i)
            if (themesOpen) {
                const auto r = juce::Rectangle<float> (60.0f + i * 190.0f, 434.0f, 170.0f, 74.0f);
                g.setColour (juce::Colour (colourOf (i, 0))); g.fillRoundedRectangle (r, 10.0f);
                g.setColour (juce::Colour (colourOf (i, 1)));
                g.fillRoundedRectangle (r.getX() + 12, r.getY() + 10, 146, 18, 6.0f);
                for (int k = 0; k < 3; ++k) g.drawEllipse (r.getX() + 24 + k * 48, r.getY() + 40, 24, 24, 4.0f);
            }
        if (! themesOpen)
            for (int i = 0; i < 7; ++i) g.drawText (fxNames[i], 20 + i * 118, 530, 112, 20, juce::Justification::centred);
    }
    void resized() override {
        prev.setBounds (170, 154, 30, 28); presets.setBounds (206, 154, 216, 28); next.setBounds (428, 154, 30, 28);
        for (int i = 0; i < 4; ++i) {
            const auto n = (size_t) i;
            const int x = 632 + (i % 2) * 106, y = 192 + (i / 2) * 68;
            pads[n].setBounds (x, y, 100, 34); speeds[n].setBounds (x, y + 37, 100, 24);
            cards[n].setBounds (60 + i * 190, 514, 170, 30);
        }
        for (int i = 0; i < 7; ++i) {
            chain[(size_t) i].setBounds (16 + i * 119, 346, 112, 28);
            knobs[(size_t) i].setBounds (20 + i * 118, 428, 112, 100);
        }
        name.setBounds (220, 386, 280, 30); save.setBounds (510, 386, 130, 30);
        tabFx.setBounds (310, 568, 110, 32); tabThemes.setBounds (440, 568, 110, 32);
        tabFx.setToggleState (! themesOpen, juce::dontSendNotification);
    }
};

struct Editor : juce::AudioProcessorEditor {
    Panel panel;
    explicit Editor (Velour& p) : AudioProcessorEditor (p), panel (p) {
        addAndMakeVisible (panel);
        setResizable (true, true);
        setResizeLimits (645, 459, 1720, 1224);
        getConstrainer()->setFixedAspectRatio (860.0 / 612.0);
        setSize (860, 612);
    }
    void resized() override {
        panel.setBounds (0, 0, 860, 612);
        panel.setTransform (juce::AffineTransform::scale ((float) getWidth() / 860.0f));
    }
};
juce::AudioProcessorEditor* Velour::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Velour(); }
