#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>

static const char* names[32] = {"Lamp Awakening","Sapphire Wish","Crystal Carpet","Djinn Laser","Golden Bubbles","Mystic Drip","Star Dust","Palace Zaps","Blue Smoke","Moon Bells","Sand Spirit","Ruby Chirp","Oasis Glass","Cobra Liquid","Comet Pluck","Secret Cave","Fairy Circuit","Turban Twist","Mirage Phase","Velvet Portal","Three Wishes","Neon Scimitar","Pearl Rain","Vapor Flute","Alchemy Acid","Silver Swarm","Desert Pulse","Hypno Ring","Spell Glitch","Aurora Harp","Deep Vessel","Grand Finale"};
static const char* knobIds[9] = {"tempo","rate","depth","vibrato","magic","gate","delay","reverb","volume"};
static const float knobLo[9] = {180,.1f,0,0,0,0,0,0,0}, knobHi[9] = {210,16,1,1,1,1,.8f,1,1}, knobDef[9] = {195,3,.4f,.2f,.4f,.7f,.35f,.35f,.7f};
static const char* swIds[5] = {"run","gateOn","delayOn","reverbOn","lfoOn"};
static const char* swNames[5] = {"Summon","Gate","Delay","Reverb","LFO"};

// Everything that makes a preset is derived from one seed number.
struct Spell { int wave; float ratio, decay, q, cut, magic, rate, depth, vibrato; int oct, bend, seq[16]; };
static Spell makeSpell (int i)
{
    juce::int64 s = i * 7919 + 13;
    auto r = [&s] { s = (s * 16807) % 2147483647; return (float) ((double) s / 2147483647.0); };
    const float ratios[8] = {1,2,3.5f,1.41f,5,.5f,7,2.76f};
    const int octs[4] = {0,12,24,12};
    Spell p;
    p.wave = i % 4; p.ratio = ratios[(i * 3) % 8]; p.decay = .05f + r() * .35f;
    p.oct = octs[(i + (i >> 2)) % 4]; p.bend = i % 3 == 1 ? 12 : (i % 5 == 0 ? -12 : 0);
    p.q = 1 + r() * 12; p.cut = 900 + r() * 7000;
    p.magic = .1f + r() * .8f; p.rate = .2f + r() * 12; p.depth = r() * .8f; p.vibrato = r() * .6f;
    for (auto& n : p.seq) n = r() < .2f ? -1 : (int) (r() * 8);
    return p;
}

struct Voice { bool on = false; double cp = 0, mp = 0; float t = 0, f = 0; };

static float blep (double p, double dt)
{
    if (p < dt)     { double x = p / dt;       return (float) (x + x - x * x - 1); }
    if (p > 1 - dt) { double x = (p - 1) / dt; return (float) (x * x + x + x + 1); }
    return 0;
}

class Genie : public juce::AudioProcessor
{
public:
    juce::AudioProcessorValueTreeState state;
    std::atomic<float> level { 0 };
    std::atomic<int> current { -1 }, hits { 0 };

    Genie() : AudioProcessor (BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo(), true)),
              state (*this, nullptr, "GENIE", layout()) { load (0); }

    static juce::AudioProcessorValueTreeState::ParameterLayout layout()
    {
        juce::AudioProcessorValueTreeState::ParameterLayout l;
        for (int i = 0; i < 9; ++i)
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { knobIds[i], 1 }, knobIds[i],
                   juce::NormalisableRange<float> (knobLo[i], knobHi[i], .01f), knobDef[i]));
        for (int i = 0; i < 5; ++i)
            l.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID { swIds[i], 1 }, swNames[i], i > 1));
        l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "seed", 1 }, "Seed", 0, 9000, 0));
        for (int i = 0; i < 16; ++i)
            l.add (std::make_unique<juce::AudioParameterInt> (juce::ParameterID { "s" + juce::String (i), 1 }, "Step " + juce::String (i + 1), -1, 7, 0));
        return l;
    }

    float get (const juce::String& id) const { return state.getRawParameterValue (id)->load(); }
    void set (const juce::String& id, float v)
    {
        auto* p = state.getParameter (id);
        p->setValueNotifyingHost (p->convertTo0to1 (v));
    }
    void load (int seed)
    {
        auto s = makeSpell (seed);
        set ("seed", (float) seed); set ("magic", s.magic); set ("rate", s.rate);
        set ("depth", s.depth); set ("vibrato", s.vibrato);
        for (int i = 0; i < 16; ++i) set ("s" + juce::String (i), (float) s.seq[i]);
    }

    void prepareToPlay (double rate, int block) override
    {
        sr = rate;
        juce::dsp::ProcessSpec spec { rate, (juce::uint32) block, 2 };
        filter.prepare (spec); filter.reset();
        delay.setMaximumDelayInSamples ((int) rate); delay.prepare (spec); delay.reset();
        reverb.setSampleRate (rate); reverb.reset();
        juce::Reverb::Parameters rp; rp.roomSize = .8f; rp.wetLevel = .33f; rp.dryLevel = 0; rp.width = 1;
        reverb.setParameters (rp);
        for (auto& v : voices) v.on = false;
    }
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& b) const override { return b.getMainOutputChannelSet() == juce::AudioChannelSet::stereo(); }

    void processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer& midi) override
    {
        juce::ScopedNoDenormals noDenormals;
        buf.clear();
        for (const auto m : midi)
            if (m.getMessage().isNoteOn()) transpose = (m.getMessage().getNoteNumber() - 45 + 120) % 12;

        const auto spell = makeSpell ((int) get ("seed"));
        const bool run = get ("run") > .5f, gateOn = get ("gateOn") > .5f;
        double bpm = get ("tempo");
        if (auto* head = getPlayHead())
            if (auto p = head->getPosition())
                if (p->getIsPlaying() && p->getBpm() && p->getPpqPosition())
                { bpm = *p->getBpm(); pos = *p->getPpqPosition() * 4; }

        const float magic = get ("magic"), vib = get ("vibrato"), gate = get ("gate"),
                    depth = get ("lfoOn") > .5f ? get ("depth") : 0.f,
                    dly = get ("delayOn") > .5f ? get ("delay") : 0.f,
                    rev = get ("reverbOn") > .5f ? get ("reverb") : 0.f,
                    vol = get ("volume") * .8f, rate = get ("rate");
        const float smooth = 1 - std::exp (-1.f / (.003f * (float) sr));
        delay.setDelay ((float) juce::jmin (sr - 1, sr * 45.0 / bpm));
        filter.setResonance (juce::jlimit (.7f, 6.f, spell.q * .5f));
        const int scale[8] = {0,1,4,5,7,8,11,12};
        double sum = 0;

        for (int i = 0; i < buf.getNumSamples(); ++i)
        {
            float target = 1;
            if (run)
            {
                const auto k = (juce::int64) std::floor (pos);
                const int step = (int) (((k % 16) + 16) % 16);
                if (k != last)
                {
                    last = k; current = step;
                    const int n = (int) get ("s" + stepIds[step]);
                    if (n >= 0)
                    {
                        voices[next] = { true, 0, 0, 0, 110.f * std::pow (2.f, (scale[n] + spell.oct + transpose) / 12.f) };
                        next = (next + 1) % 8; ++hits;
                    }
                }
                if (gateOn && pos - std::floor (pos) >= .5) target = 1 - gate;
                pos += bpm * 4 / 60 / sr;
            }
            else { pos = 0; last = -1000; current = -1; }

            vibPhase = std::fmod (vibPhase + 7.0 / sr, 1.0);
            lfoPhase = std::fmod (lfoPhase + rate / sr, 1.0);
            const float vibMul = std::pow (2.f, vib * 80 * (float) std::sin (vibPhase * juce::MathConstants<double>::twoPi) / 1200);
            float x = 0;

            for (auto& v : voices)
            {
                if (! v.on) continue;
                const float len = spell.decay + .03f;
                if (v.t >= len) { v.on = false; continue; }
                const float bend = std::pow (2.f, spell.bend / 12.f * (1 - juce::jmin (1.f, v.t / .05f)));
                const float f = v.f * bend;
                const float index = juce::jmax (1.f, v.f * magic * 6);
                const float mod = (float) std::sin (v.mp * juce::MathConstants<double>::twoPi) * index * std::pow (1 / index, v.t / len);
                const double inc = (f * vibMul + mod) / sr, dt = juce::jlimit (1e-6, .5, std::abs (inc));
                const double ph = v.cp;
                float o = spell.wave == 0 ? (float) std::sin (ph * juce::MathConstants<double>::twoPi)
                        : spell.wave == 1 ? (float) (1 - 4 * std::abs (ph - .5))
                        : spell.wave == 2 ? (float) (2 * ph - 1) - blep (ph, dt)
                        : (ph < .5 ? 1.f : -1.f) + blep (ph, dt) - blep (std::fmod (ph + .5, 1.0), dt);
                const float env = v.t < .004f ? v.t / .004f : std::pow (.0045f, (v.t - .004f) / (len - .004f));
                x += o * env * .22f;
                v.cp += inc; v.cp -= std::floor (v.cp);
                v.mp += f * spell.ratio / sr; v.mp -= std::floor (v.mp);
                v.t += (float) (1 / sr);
            }

            gain += (target - gain) * smooth;
            if (i % 16 == 0)
                filter.setCutoffFrequency (juce::jlimit (40.f, (float) sr * .45f,
                    spell.cut * std::pow (2.f, depth * 2 * (float) std::sin (lfoPhase * juce::MathConstants<double>::twoPi))));
            x = filter.processSample (0, x * gain);

            const float echo = delay.popSample (0);
            delay.pushSample (0, x + echo * (dly > 0 ? .45f : 0.f));
            float l = x, r = x;
            reverb.processStereo (&l, &r, 1);
            l = std::tanh ((x + echo * dly + l * rev) * vol);
            r = std::tanh ((x + echo * dly + r * rev) * vol);
            buf.setSample (0, i, l); buf.setSample (1, i, r);
            sum += std::abs (l);
        }
        level = (float) (sum / juce::jmax (1, buf.getNumSamples()));
    }

    const juce::String getName() const override { return "Genie Lamp"; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 3; }
    int getNumPrograms() override { return 32; }
    int getCurrentProgram() override { const int s = (int) get ("seed"); return s < 32 ? s : 0; }
    void setCurrentProgram (int i) override { if (i != getCurrentProgram()) load (i); }
    const juce::String getProgramName (int i) override { return names[juce::jlimit (0, 31, i)]; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock& m) override
    {
        if (auto xml = state.copyState().createXml()) copyXmlToBinary (*xml, m);
    }
    void setStateInformation (const void* d, int n) override
    {
        if (auto xml = getXmlFromBinary (d, n)) state.replaceState (juce::ValueTree::fromXml (*xml));
    }
    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override;

private:
    double sr = 44100, pos = 0, lfoPhase = 0, vibPhase = 0;
    juce::int64 last = -1000;
    int next = 0, transpose = 0;
    float gain = 1;
    const juce::String stepIds[16] = {"0","1","2","3","4","5","6","7","8","9","10","11","12","13","14","15"};
    Voice voices[8];
    juce::dsp::StateVariableTPTFilter<float> filter;
    juce::dsp::DelayLine<float> delay;
    juce::Reverb reverb;
};

static const juce::Colour goldC (0xffe5b341), blueC (0xff35c8ff), nightC (0xff070b2a);

struct GoldLook : juce::LookAndFeel_V4
{
    GoldLook()
    {
        setColour (juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
        setColour (juce::ComboBox::backgroundColourId, nightC);
        setColour (juce::ComboBox::outlineColourId, goldC);
    }
    void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h, float v, float a0, float a1, juce::Slider&) override
    {
        auto b = juce::Rectangle<int> (x, y, w, h).toFloat();
        const float d = juce::jmin (b.getWidth(), b.getHeight()) - 4;
        b = b.withSizeKeepingCentre (d, d);
        g.setGradientFill ({ juce::Colour (0xfffff6c9), b.getX(), b.getY(), juce::Colour (0xff6d4a08), b.getRight(), b.getBottom(), true });
        g.fillEllipse (b);
        juce::Path p; p.addRoundedRectangle (-2.f, -d / 2 + 4, 4.f, d * .34f, 2.f);
        g.setColour (juce::Colour (0xff0b2f86));
        g.fillPath (p, juce::AffineTransform::rotation (a0 + v * (a1 - a0)).translated (b.getCentreX(), b.getCentreY()));
    }
    void drawButtonBackground (juce::Graphics& g, juce::Button& btn, const juce::Colour&, bool, bool) override
    {
        auto b = btn.getLocalBounds().toFloat().reduced (3);
        juce::Path p; p.addRoundedRectangle (b, 12);
        if (btn.getToggleState()) juce::DropShadow (blueC, 12, {}).drawForPath (g, p);
        g.setGradientFill ({ juce::Colour (0xfffff3bd), 0, b.getY(), btn.getToggleState() ? blueC : juce::Colour (0xff9a6c14), 0, b.getBottom(), false });
        g.fillPath (p);
    }
    void drawButtonText (juce::Graphics& g, juce::TextButton& b, bool, bool) override
    {
        g.setColour (juce::Colour (0xff231700));
        g.setFont (juce::Font (juce::FontOptions (14.f, juce::Font::bold)));
        g.drawText (b.getButtonText(), b.getLocalBounds(), juce::Justification::centred);
    }
};

// The whole screen is drawn at 520 x 820 and scaled to the window.
struct Panel : juce::Component, private juce::Timer
{
    Genie& genie;
    juce::Slider knobs[9];
    juce::TextButton switches[5], steps[16], wish { "Randomize" };
    juce::ComboBox preset;
    std::unique_ptr<juce::SliderParameterAttachment> knobLinks[9];
    std::unique_ptr<juce::ButtonParameterAttachment> swLinks[5];
    float energy = 0, flash = 0, time = 0;
    int seen = 0;

    explicit Panel (Genie& p) : genie (p)
    {
        for (int i = 0; i < 9; ++i)
        {
            auto& k = knobs[i];
            k.setSliderStyle (juce::Slider::RotaryVerticalDrag);
            k.setTextBoxStyle (juce::Slider::TextBoxBelow, true, 70, 16);
            addAndMakeVisible (k);
            k.setBounds (20 + (i % 5) * 96, 448 + (i / 5) * 96, 96, 76);
            knobLinks[i] = std::make_unique<juce::SliderParameterAttachment> (*genie.state.getParameter (knobIds[i]), k);
        }
        for (int i = 0; i < 5; ++i)
        {
            auto& b = switches[i];
            b.setButtonText (swNames[i]); b.setClickingTogglesState (true);
            addAndMakeVisible (b);
            b.setBounds (20 + i * 96, 404, 96, 36);
            swLinks[i] = std::make_unique<juce::ButtonParameterAttachment> (*genie.state.getParameter (swIds[i]), b);
        }
        for (int i = 0; i < 16; ++i)
        {
            addAndMakeVisible (steps[i]);
            steps[i].setBounds (20 + (i % 8) * 60, 652 + (i / 8) * 76, 60, 72);
            steps[i].onClick = [this, i]
            {
                const auto id = "s" + juce::String (i);
                const int v = (int) genie.get (id);
                genie.set (id, v >= 7 ? -1.f : (float) v + 1);
            };
        }
        for (int i = 0; i < 32; ++i) preset.addItem (juce::String (i + 1) + ". " + names[i], i + 1);
        preset.onChange = [this] { if (preset.getSelectedId() > 0) genie.load (preset.getSelectedId() - 1); };
        addAndMakeVisible (preset); preset.setBounds (20, 366, 340, 32);
        wish.onClick = [this] { genie.load (32 + juce::Random::getSystemRandom().nextInt (8968)); };
        addAndMakeVisible (wish); wish.setBounds (368, 364, 132, 36);
        setSize (520, 820);
        startTimerHz (30);
    }

    void timerCallback() override
    {
        const int seed = (int) genie.get ("seed"), h = genie.hits;
        preset.setSelectedId (seed < 32 ? seed + 1 : 0, juce::dontSendNotification);
        if (h != seen) { seen = h; flash = 1; }
        energy += (juce::jmin (1.f, genie.level * 5) - energy) * .3f;
        flash *= .82f; time += .033f;
        for (int i = 0; i < 16; ++i)
        {
            const int n = (int) genie.get ("s" + juce::String (i));
            steps[i].setButtonText (n < 0 ? "-" : juce::String (n + 1));
            steps[i].setToggleState (genie.current == i, juce::dontSendNotification);
        }
        repaint();
    }

    void shape (juce::Graphics& g, const char* svg, juce::Colour top, juce::Colour bottom, float glow, juce::AffineTransform t)
    {
        auto p = juce::Drawable::parseSVGPath (svg);
        p.applyTransform (t);
        if (glow > 0) juce::DropShadow (blueC.withAlpha (.8f), (int) glow, {}).drawForPath (g, p);
        auto b = p.getBounds();
        g.setGradientFill ({ top, 0, b.getY(), bottom, 0, b.getBottom(), false });
        g.fillPath (p);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (nightC);
        g.setColour (goldC);
        g.drawRoundedRectangle (10, 356, 500, 456, 28, 3);
        g.setFont (juce::Font (juce::FontOptions ("Georgia", 26.f, juce::Font::bold)));
        g.drawText ("Genie Lamp", 0, 4, 520, 32, juce::Justification::centred);
        g.setColour (juce::Colours::white);
        g.setFont (13.f);
        for (int i = 0; i < 9; ++i)
            g.drawText (knobIds[i], knobs[i].getX(), knobs[i].getBottom(), 96, 16, juce::Justification::centred);

        const juce::Colour light (0xff8fe6ff), deep (0xff0d5fc4), gold1 (0xfffff0a0), gold2 (0xff8c5f0c);
        const float bob = std::sin (time * 2) * 5 - energy * 16, sway = std::sin (time * 3) * (4 + energy * 14), arm = energy * 24 + flash * 8;
        const auto body = juce::AffineTransform::translation (262 + sway, bob - 4);

        auto tail = juce::Path();
        tail.startNewSubPath (352, 318);
        tail.cubicTo (420, 256, 190, 276, 232 + sway, 218 + bob);
        tail.lineTo (292 + sway, 218 + bob);
        tail.cubicTo (300, 276, 450, 246, 366, 322);
        tail.closeSubPath();
        juce::DropShadow (blueC, 20 + (int) (energy * 30), {}).drawForPath (g, tail);
        g.setColour (juce::Colour (0xff1e8fe8).withAlpha (.8f));
        g.fillPath (tail);

        for (float side : { -1.f, 1.f })
        {
            const auto t = juce::AffineTransform::translation (0, -arm).scaled (side, 1).followedBy (body);
            shape (g, "M38 128 C76 130 92 160 118 140 C128 118 126 100 122 90 L140 88 C154 120 148 160 124 178 C96 196 66 176 44 166Z", light, deep, 10, t);
            shape (g, "M119 96 L143 93 L146 111 L123 114Z", gold1, gold2, 0, t);
            shape (g, "M122 90 C108 74 112 58 120 62 L126 74 L130 52 L137 73 L148 58 L142 89Z", light, deep, 8 + energy * 25, t);
        }
        shape (g, "M-30 110 C-62 116 -52 165 -32 188 C-24 205 -28 220 -32 232 L32 232 C28 220 24 205 32 188 C52 165 62 116 30 110Z", light, deep, 16, body);
        shape (g, "M-33 215 Q0 232 33 215 L31 234 Q0 248 -31 234Z", gold1, gold2, 0, body);
        shape (g, "M-30 72 L-48 62 L-29 92Z M30 72 L48 62 L29 92Z", light, deep, 0, body);
        shape (g, "M-31 70 C-34 128 -12 128 0 128 C12 128 34 128 31 70 C20 48 -20 48 -31 70Z", light, deep, 10, body);
        shape (g, "M-27 94 Q0 108 27 94 Q30 140 0 166 Q-30 140 -27 94Z", juce::Colours::white, juce::Colour (0xff2a9be0), 0, body);
        shape (g, "M-13 104 Q0 112 13 104 Q0 122 -13 104Z", nightC, nightC, 0, body);
        shape (g, "M-24 79 Q-13 72 -4 82 Q-14 88 -24 79Z M24 79 Q13 72 4 82 Q14 88 24 79Z", juce::Colours::white, light, 8 + energy * 24, body);
        shape (g, "M-27 70 L-3 76 L-4 71 L-26 63Z M27 70 L3 76 L4 71 L26 63Z", juce::Colours::white, juce::Colours::white, 0, body);
        shape (g, "M-36 65 C-50 25 -20 12 0 14 C28 10 52 28 36 65 Q0 46 -36 65Z", juce::Colour (0xff3b4fe0), juce::Colour (0xff111a6e), 12, body);
        shape (g, "M0 31 L9 43 L0 57 L-9 43Z", juce::Colours::white, blueC, 14 + flash * 30, body);

        const auto lamp = juce::AffineTransform::translation (0, -4);
        shape (g, "M160 322 Q250 298 320 324 Q350 328 370 312 Q366 348 306 352 Q276 372 224 362 Q170 356 160 322Z", gold1, gold2, 8 + flash * 20, lamp);
        shape (g, "M164 326 C116 302 112 364 190 350 L188 341 C138 352 134 318 168 338Z M214 315 Q242 286 270 316Z", gold1, gold2, 0, lamp);

        g.setColour (juce::Colour (0xfffff6c0).withAlpha (flash));
        for (int i = 0; i < 9; ++i)
            g.fillEllipse (90 + std::fmod (i * 137.f, 340.f), 50 + std::fmod (i * 89.f + time * 20, 220.f), 2 + flash * 4, 2 + flash * 4);
    }
};

struct Editor : juce::AudioProcessorEditor
{
    GoldLook look;
    Panel panel;
    explicit Editor (Genie& p) : AudioProcessorEditor (p), panel (p)
    {
        panel.setLookAndFeel (&look);
        addAndMakeVisible (panel);
        setResizable (true, true);
        setResizeLimits (364, 574, 780, 1230);
        getConstrainer()->setFixedAspectRatio (520.0 / 820.0);
        setSize (442, 697);
    }
    ~Editor() override { panel.setLookAndFeel (nullptr); }
    void resized() override { panel.setTransform (juce::AffineTransform::scale ((float) getWidth() / 520.f)); }
};

juce::AudioProcessorEditor* Genie::createEditor() { return new Editor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new Genie(); }
