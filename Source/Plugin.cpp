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
static juce::String onId (int i) { return juce::String (fxNames[i]) + "On"; }

class Velour : public juce::AudioProcessor {
public:
    juce::AudioProcessorValueTreeState apvts;
    static constexpr int history = 96;
    std::array<std::atomic<float>, history> levels {};
    std::atomic<int> head { 0 };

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
        for (int i = 0; i < 4; ++i) {
            padMix[i].reset (s, i == 2 ? 0.003 : 0.03);
            padMix[i].setCurrentAndTargetValue (padOn (i) ? 1.0f : 0.0f);
        }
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
        for (int i = 0; i < 4; ++i) padMix[i].setTargetValue (padOn (i) ? 1.0f : 0.0f);
        const bool stopNow = padOn (3);
        if (stopNow && ! stopped) { tread = twrite; speed = 1; }
        stopped = stopNow;
        using C = juce::IIRCoefficients;
        for (int s = 0; s < n; ++s) {
            const float rad = padMix[0].getNextValue(), und = padMix[1].getNextValue(),
                        stu = padMix[2].getNextValue(), tp = padMix[3].getNextValue();
            if (s % 32 == 0) {
                const double open = juce::jmin (20000.0, sr * 0.45), radio = open * std::pow (3000.0 / open, (double) rad);
                const C hp = C::makeHighPass (sr, 10.0 + 690.0 * rad);
                const C lp = C::makeLowPass (sr, radio * std::pow (500.0 / radio, (double) und));
                for (auto& ch : padFilter) { ch[0].setCoefficients (hp); ch[1].setCoefficients (lp); }
            }
            speed += (stopped ? -speed : 1.0 - speed) / (sr * (stopped ? 0.45 : 0.08));
            const int i0 = (int) tread; const float fr = (float) (tread - i0);
            const float gate = std::fmod (beat * 4.0, 1.0) < 0.5 ? 1.0f : 0.0f;
            for (int ch = 0; ch < 2; ++ch) {
                auto* data = buf.getWritePointer (ch);
                float v = data[s];
                const float filtered = padFilter[ch][1].processSingleSampleRaw (padFilter[ch][0].processSingleSampleRaw (v));
                v += juce::jmax (rad, und) * (filtered - v);
                v *= 1 - stu * (1 - gate);
                tape[ch][(size_t) twrite] = v;
                const float slow = tape[ch][(size_t) i0] * (1 - fr) + tape[ch][(size_t) ((i0 + 1) % size)] * fr;
                data[s] = v + tp * (slow * (float) juce::jmin (1.0, speed * 4.0) - v);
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
                const C hp = C::makeHighPass (sr, 20 + 220 * co);
                const C lp = C::makeLowPass (sr, juce::jmin (top, 20000.0 * std::pow (0.35, (double) co)));
                const C mid = C::makePeakFilter (sr, 1800, 0.8, juce::Decibels::decibelsToGain (3.5f * co));
                const C mot = C::makeLowPass (sr, juce::jlimit (200.0, top, 20000.0 - 13000.0 * mo + 800.0 * mo * std::sin (juce::MathConstants<double>::twoPi * phase)));
                for (auto& c : filt) { c[0].setCoefficients (hp); c[1].setCoefficients (lp); c[2].setCoefficients (mid); c[3].setCoefficients (mot); }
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
        reverb.processStereo (wet.getWritePointer (0), wet.getWritePointer (1), n);
        const float space = amt[6].getCurrentValue() * 0.28f;
        buf.addFromWithRamp (0, 0, wet.getReadPointer (0), n, lastSpace, space);
        buf.addFromWithRamp (1, 0, wet.getReadPointer (1), n, lastSpace, space);
        lastSpace = space;
        performance (buf, bpm);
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
    juce::SmoothedValue<float> padMix[4];
    juce::IIRFilter padFilter[2][2];
    std::vector<float> tape[2];
    int twrite = 0;
    double tread = 0, speed = 1, beat = 0;
    bool stopped = false;
};

// Right-click a knob to type the percentage
struct Knob : juce::Slider {
    void mouseDown (const juce::MouseEvent& e) override {
        if (e.mods.isPopupMenu()) showTextBox(); else juce::Slider::mouseDown (e);
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (! e.mods.isPopupMenu()) juce::Slider::mouseDrag (e); }
};

struct Panel : juce::Component, juce::Timer {
    Velour& proc;
    juce::LookAndFeel_V4 look;
    std::array<Knob, 7> knobs;
    std::array<juce::ToggleButton, 7> toggles;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::SliderAttachment>, 7> sa;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>, 7> ba;
    juce::ComboBox presets, themes;
    juce::TextEditor name;
    juce::TextButton save { "Save preset" };
    juce::Colour bg, accent;
    std::array<juce::TextButton, 4> pads;
    std::array<std::unique_ptr<juce::AudioProcessorValueTreeState::ButtonAttachment>, 4> pa;
    bool dragging = false;
    static juce::Rectangle<int> planet() { return { 560, 60, 184, 170 }; }
    void gesture (int i, bool begin) {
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
    void mouseDown (const juce::MouseEvent& e) override {
        if (! planet().toFloat().contains (e.position)) return;
        dragging = true; gesture (5, true); gesture (6, true); moveTo (e.position);
    }
    void mouseDrag (const juce::MouseEvent& e) override { if (dragging) moveTo (e.position); }
    void mouseUp (const juce::MouseEvent&) override {
        if (dragging) { gesture (5, false); gesture (6, false); dragging = false; }
    }
    juce::File folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory).getChildFile ("iRigen/Presets");
    juce::Array<juce::File> files;

    explicit Panel (Velour& p) : proc (p) {
        setLookAndFeel (&look);
        for (int i = 0; i < 7; ++i) {
            auto& k = knobs[(size_t) i];
            k.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            k.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 22);
            addAndMakeVisible (k);
            sa[(size_t) i] = std::make_unique<juce::AudioProcessorValueTreeState::SliderAttachment> (p.apvts, fxNames[i], k);
            k.textFromValueFunction = [] (double v) { return juce::String (juce::roundToInt (v)) + "%"; };
            k.valueFromTextFunction = [] (const juce::String& t) { return t.getDoubleValue(); };
            k.updateText();
            auto& t = toggles[(size_t) i];
            t.setButtonText (fxNames[i]); addAndMakeVisible (t);
            ba[(size_t) i] = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (p.apvts, onId (i), t);
        }
        for (int i = 0; i < 4; ++i) {
            auto& b = pads[(size_t) i];
            b.setButtonText (padNames[i]); b.setClickingTogglesState (true); addAndMakeVisible (b);
            pa[(size_t) i] = std::make_unique<juce::AudioProcessorValueTreeState::ButtonAttachment> (p.apvts, padIds[i], b);
        }
        for (auto* c : std::initializer_list<juce::Component*> { &presets, &name, &save, &themes }) addAndMakeVisible (*c);
        presets.setTextWhenNothingSelected ("Presets");
        name.setTextToShowWhenEmpty ("New preset name", juce::Colours::grey);
        refresh();
        presets.onChange = [this] { load (presets.getSelectedId()); };
        save.onClick = [this] {
            const auto n = juce::File::createLegalFileName (name.getText().trim());
            if (n.isEmpty()) return;
            folder.createDirectory();
            if (auto xml = proc.apvts.copyState().createXml()) xml->writeTo (folder.getChildFile (n + ".xml"));
            refresh();
            presets.setText (n, juce::dontSendNotification);
        };
        themes.addItemList ({ "Violet", "Ice", "Ember", "Acid" }, 1);
        themes.onChange = [this] { theme (themes.getSelectedId() - 1); };
        const int t = juce::jlimit (0, 3, (int) p.apvts.state.getProperty ("theme", 0));
        themes.setSelectedId (t + 1, juce::dontSendNotification);
        theme (t);
        startTimerHz (30);
    }
    ~Panel() override { setLookAndFeel (nullptr); }
    void refresh() {
        presets.clear (juce::dontSendNotification);
        for (int i = 0; i < 5; ++i) presets.addItem (factoryNames[i], i + 1);
        files = folder.findChildFiles (juce::File::findFiles, false, "*.xml");
        for (int i = 0; i < files.size(); ++i) presets.addItem (files[i].getFileNameWithoutExtension(), 100 + i);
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
    void theme (int t) {
        static const juce::uint32 cols[4][2] = { {0xff0d0914, 0xffb46cff}, {0xff07121a, 0xff5fd4ff},
                                                 {0xff140808, 0xffff6a4d}, {0xff0a1006, 0xffb6ff3b} };
        bg = juce::Colour (cols[t][0]); accent = juce::Colour (cols[t][1]);
        proc.apvts.state.setProperty ("theme", t, nullptr);
        look.setColour (juce::Slider::rotarySliderFillColourId, accent);
        look.setColour (juce::Slider::thumbColourId, juce::Colours::white);
        look.setColour (juce::ToggleButton::tickColourId, accent);
        look.setColour (juce::ComboBox::backgroundColourId, bg);
        look.setColour (juce::ComboBox::outlineColourId, accent);
        look.setColour (juce::TextEditor::backgroundColourId, bg);
        look.setColour (juce::TextButton::buttonColourId, bg.brighter (0.15f));
        look.setColour (juce::PopupMenu::backgroundColourId, bg);
        look.setColour (juce::TextButton::buttonOnColourId, accent);
        look.setColour (juce::TextButton::textColourOnId, juce::Colours::black);
        sendLookAndFeelChange(); repaint();
    }
    float spin = 0, energy = 0;
    void timerCallback() override {
        const int h = proc.head.load();
        const float level = proc.levels[(size_t) ((h + Velour::history - 1) % Velour::history)].load();
        energy += (juce::jlimit (0.0f, 1.0f, level) - energy) * 0.25f;
        spin += 0.012f + energy * 0.1f;
        repaint (screen()); repaint (side());
    }
    void drawOrb (juce::Graphics& g) {
        const auto box = side().toFloat();
        g.setColour (juce::Colours::black); g.fillRoundedRectangle (box, 16.0f);
        const float ca = std::cos (spin), sa = std::sin (spin);
        for (int i = 0; i < 360; ++i) {
            const float y = 1.0f - 2.0f * ((float) i + 0.5f) / 360.0f, r = std::sqrt (1.0f - y * y), a = (float) i * 2.39996f;
            const float x = std::cos (a) * r, z = std::sin (a) * r;
            const float w = 1.0f + std::sin (x * 4 + spin * 3) * std::sin (y * 5 + spin * 2) * (0.12f + energy * 0.6f);
            const float X = (x * ca + z * sa) * w, Z = (z * ca - x * sa) * w, s = 1.0f / (1.9f - Z * 0.55f), dot = juce::jmax (1.2f, s * 5.0f);
            g.setColour (accent.withAlpha (juce::jlimit (0.15f, 1.0f, 0.25f + 0.75f * (Z + 1.3f) / 2.6f)));
            g.fillEllipse (box.getCentreX() + X * 72.0f * s - dot / 2, box.getY() + 85.0f + y * w * 72.0f * s - dot / 2, dot, dot);
        }
        const auto r = planet().toFloat().reduced (6.0f);
        const float echo = proc.apvts.getRawParameterValue ("Echo")->load() * 0.01f,
                    space = proc.apvts.getRawParameterValue ("Space")->load() * 0.01f;
        g.setColour (juce::Colours::white);
        g.fillEllipse (r.getX() + r.getWidth() * echo - 5, r.getBottom() - r.getHeight() * space - 5, 10, 10);
    }
    static juce::Rectangle<int> screen() { return { 16, 60, 532, 260 }; }
    static juce::Rectangle<int> side() { return { 560, 60, 184, 260 }; }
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
    void drawLogo (juce::Graphics& g) {
        if (logo.isNull() || logoColour != accent) buildLogo();
        g.drawImage (logo, juce::Rectangle<float> (82.0f, 56.0f, 400.0f, 139.0f));
    }
    void paint (juce::Graphics& g) override {
        g.fillAll (bg);
        const auto s = screen().toFloat();
        g.setGradientFill (juce::ColourGradient (accent.withAlpha (0.28f), s.getCentreX(), s.getCentreY(), juce::Colours::black, s.getX(), s.getY(), true));
        g.fillRoundedRectangle (s, 16.0f);
        const int h = proc.head.load();
        const float step = (s.getWidth() - 24) / Velour::history;
        for (int i = 0; i < Velour::history; ++i) {
            const float v = std::sqrt (juce::jlimit (0.0f, 1.0f, proc.levels[(size_t) ((h + i) % Velour::history)].load()));
            const float bh = juce::jmax (3.0f, v * s.getHeight() * 0.85f);
            g.setColour (accent.interpolatedWith (juce::Colours::white, v * 0.5f).withAlpha (0.35f + 0.65f * (float) i / Velour::history));
            g.fillRoundedRectangle (s.getX() + 12 + i * step, s.getCentreY() - bh / 2, step * 0.6f, bh, step * 0.3f);
        }
        drawLogo (g);
        drawOrb (g);
    }
    void resized() override {
        for (int i = 0; i < 4; ++i) pads[(size_t) i].setBounds (566 + (i % 2) * 88, 236 + (i / 2) * 40, 84, 36);
        themes.setBounds (624, 16, 120, 30);
        presets.setBounds (16, 334, 280, 30); name.setBounds (320, 334, 280, 30); save.setBounds (616, 334, 128, 30);
        for (int i = 0; i < 7; ++i) {
            const int x = 16 + i * 104;
            knobs[(size_t) i].setBounds (x, 380, 104, 100);
            toggles[(size_t) i].setBounds (x + 14, 486, 90, 26);
        }
    }
};

struct Editor : juce::AudioProcessorEditor {
    Panel panel;
    explicit Editor (Velour& p) : AudioProcessorEditor (p), panel (p) {
        addAndMakeVisible (panel);
        setResizable (true, true);
        setResizeLimits (570, 390, 1520, 1040);
        getConstrainer()->setFixedAspectRatio (760.0 / 520.0);
        setSize (760, 520);
    }
    void resized() override {
        panel.setBounds (0, 0, 760, 520);
        panel.setTransform (juce::AffineTransform::scale ((float) getWidth() / 760.0f));
    }
};
juce::AudioProcessorEditor* Velour::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Velour(); }
