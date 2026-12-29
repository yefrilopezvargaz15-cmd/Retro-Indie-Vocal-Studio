#include "Plugin.h"

using APVTS = juce::AudioProcessorValueTreeState;

APVTS::ParameterLayout RetroProcessor::layout()
{
    APVTS::ParameterLayout l;
    auto add = [&l] (const char* id, const char* name, float lo, float hi, float def)
    {
        l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, name,
               juce::NormalisableRange<float> (lo, hi, 0.1f), def));
    };
    add ("in", "Input dB", -24, 24, 0);
    add ("cut", "Low Cut Hz", 20, 250, 80);
    add ("pres", "Presence dB", -12, 12, 0);
    add ("thr", "Comp Thresh dB", -48, 0, -18);
    add ("ratio", "Comp Ratio", 1, 12, 3);
    add ("out", "Output dB", -24, 24, 0);
    return l;
}

RetroProcessor::RetroProcessor()
    : AudioProcessor (BusesProperties().withInput ("Input", juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      params (*this, nullptr, "STATE", layout())
{
    writerThread.startThread();
}

bool RetroProcessor::isBusesLayoutSupported (const BusesLayout& b) const
{
    auto set = b.getMainOutputChannelSet();
    return set == b.getMainInputChannelSet()
        && (set == juce::AudioChannelSet::mono() || set == juce::AudioChannelSet::stereo());
}

void RetroProcessor::updateDsp()
{
    using C = juce::dsp::IIR::ArrayCoefficients<float>;
    const double sr = rate.load();
    *lowCut.state = C::makeHighPass (sr, params.getRawParameterValue ("cut")->load());
    *presence.state = C::makePeakFilter (sr, 3500.0f, 0.8f,
        juce::Decibels::decibelsToGain (params.getRawParameterValue ("pres")->load()));
    comp.setThreshold (params.getRawParameterValue ("thr")->load());
    comp.setRatio (params.getRawParameterValue ("ratio")->load());
}

void RetroProcessor::prepareToPlay (double sr, int blockSize)
{
    stopRecording();
    rate = sr;
    juce::dsp::ProcessSpec spec { sr, (juce::uint32) blockSize, (juce::uint32) getTotalNumOutputChannels() };
    updateDsp();
    comp.setAttack (8.0f);
    comp.setRelease (120.0f);
    lowCut.prepare (spec);
    presence.prepare (spec);
    comp.prepare (spec);
}

void RetroProcessor::processBlock (juce::AudioBuffer<float>& buf, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int n = buf.getNumSamples(), chans = buf.getNumChannels();
    if (n == 0 || chans == 0) return;

    buf.applyGain (juce::Decibels::decibelsToGain (params.getRawParameterValue ("in")->load()));
    inLevel = buf.getMagnitude (0, n);

    {   // Record the signal before EQ and compression
        const juce::SpinLock::ScopedTryLockType lock (writerLock);
        if (lock.isLocked())
            if (auto* w = activeWriter.load())
                w->write (buf.getArrayOfReadPointers(), n);
    }

    int p = pitchPos.load();
    for (int i = 0; i < n; ++i)
    {
        const float s = buf.getSample (0, i);
        pitchRing[(size_t) p] = s;
        p = (p + 1) % pitchSize;
    }
    pitchPos = p;

    // Dry peaks for this block, taken before processing overwrites the buffer
    const int step = 256;
    std::array<float, 64> dry {};
    for (int i = 0; i < n; ++i)
    {
        auto& d = dry[(size_t) juce::jmin (63, i / step)];
        d = juce::jmax (d, std::abs (buf.getSample (0, i)));
    }

    updateDsp();
    juce::dsp::AudioBlock<float> block (buf);
    juce::dsp::ProcessContextReplacing<float> ctx (block);
    lowCut.process (ctx);
    presence.process (ctx);
    comp.process (ctx);
    buf.applyGain (juce::Decibels::decibelsToGain (params.getRawParameterValue ("out")->load()));
    outLevel = buf.getMagnitude (0, n);

    for (int i = 0; i < n; ++i)
    {
        dryPeak = juce::jmax (dryPeak, dry[(size_t) juce::jmin (63, i / step)]);
        wetPeak = juce::jmax (wetPeak, std::abs (buf.getSample (0, i)));
        if (++peakCount >= step)
        {
            const int pos = scopePos.load();
            dryScope[(size_t) pos] = dryPeak;
            wetScope[(size_t) pos] = wetPeak;
            scopePos = (pos + 1) % scopeSize;
            dryPeak = wetPeak = 0;
            peakCount = 0;
        }
    }
}

bool RetroProcessor::startRecording()
{
    stopRecording();
    const double sr = rate.load();
    if (sr <= 0) return false;

    auto dir = juce::File::getSpecialLocation (juce::File::userDocumentsDirectory).getChildFile ("Retro Recordings");
    if (! dir.createDirectory()) return false;
    auto file = dir.getNonexistentChildFile ("Voz_" + juce::Time::getCurrentTime().formatted ("%Y%m%d_%H%M%S"), ".wav");

    auto stream = file.createOutputStream();
    if (stream == nullptr) return false;
    juce::WavAudioFormat wav;
    auto* w = wav.createWriterFor (stream.get(), sr, (unsigned int) getTotalNumInputChannels(), 24, {}, 0);
    if (w == nullptr) return false;
    stream.release(); // the writer owns it now

    writer = std::make_unique<juce::AudioFormatWriter::ThreadedWriter> (w, writerThread, 1 << 17);
    const juce::SpinLock::ScopedLockType lock (writerLock);
    activeWriter = writer.get();
    return true;
}

void RetroProcessor::stopRecording()
{
    {
        const juce::SpinLock::ScopedLockType lock (writerLock);
        activeWriter = nullptr;
    }
    writer.reset();
}

void RetroProcessor::getStateInformation (juce::MemoryBlock& data)
{
    if (auto xml = params.copyState().createXml())
        copyXmlToBinary (*xml, data);
}

void RetroProcessor::setStateInformation (const void* data, int size)
{
    if (auto xml = getXmlFromBinary (data, size))
        if (xml->hasTagName (params.state.getType()))
            params.replaceState (juce::ValueTree::fromXml (*xml));
}

// YIN pitch detection, runs on the UI thread
static float detectPitch (const std::array<float, RetroProcessor::pitchSize>& x, double sr)
{
    constexpr int half = RetroProcessor::pitchSize / 2;
    float energy = 0;
    for (float s : x) energy += s * s;
    if (sr <= 0 || energy / (float) x.size() < 1.0e-5f) return 0;

    const int maxTau = juce::jmin (half, (int) (sr / 70.0));
    const int minTau = (int) (sr / 1000.0);
    float sum = 0, prev = 1, prev2 = 1;
    for (int tau = 1; tau < maxTau; ++tau)
    {
        float d = 0;
        for (int i = 0; i < half; ++i)
        {
            const float diff = x[(size_t) i] - x[(size_t) (i + tau)];
            d += diff * diff;
        }
        sum += d;
        const float cur = sum > 0 ? d * (float) tau / sum : 1.0f;
        if (tau > minTau && prev < 0.15f && cur >= prev)
        {
            const float denom = prev2 - 2 * prev + cur;
            const float shift = denom != 0 ? 0.5f * (prev2 - cur) / denom : 0.0f;
            return (float) (sr / (tau - 1 + shift));
        }
        prev2 = prev;
        prev = cur;
    }
    return 0;
}

class RetroEditor : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit RetroEditor (RetroProcessor& p) : AudioProcessorEditor (p), proc (p)
    {
        const char* ids[] = { "in", "cut", "pres", "thr", "ratio", "out" };
        const char* names[] = { "INPUT dB", "LOW CUT Hz", "PRESENCE dB", "THRESH dB", "RATIO", "OUTPUT dB" };
        for (int i = 0; i < 6; ++i)
        {
            auto& s = knobs[(size_t) i];
            s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            s.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 80, 18);
            s.setColour (juce::Slider::rotarySliderFillColourId, juce::Colour (0xffffb000));
            s.setColour (juce::Slider::thumbColourId, juce::Colours::silver);
            addAndMakeVisible (s);
            links[(size_t) i] = std::make_unique<APVTS::SliderAttachment> (proc.params, ids[i], s);
            labels[(size_t) i].setText (names[i], juce::dontSendNotification);
            labels[(size_t) i].setJustificationType (juce::Justification::centred);
            addAndMakeVisible (labels[(size_t) i]);
        }
        rec.onClick = [this]
        {
            if (proc.isRecording()) proc.stopRecording();
            else if (! proc.startRecording()) status = "No se pudo crear el WAV";
        };
        addAndMakeVisible (rec);
        setSize (780, 500);
        startTimerHz (30);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff6b3a1f));                 // wood
        g.setColour (juce::Colour (0xff2b2a28));               // chassis
        g.fillRoundedRectangle (getLocalBounds().reduced (10).toFloat(), 8);
        g.setColour (juce::Colour (0xfff2e8d0));
        g.setFont (26.0f);
        g.drawText ("RETRO INDIE VOCAL STUDIO", 0, 14, getWidth(), 34, juce::Justification::centred);

        const juce::Rectangle<int> crt (30, 56, 720, 260);
        g.setColour (juce::Colour (0xff04180b));
        g.fillRoundedRectangle (crt.toFloat(), 12);

        const float mid = 200.0f, x0 = 40.0f, w = 700.0f / RetroProcessor::scopeSize;
        const int start = proc.scopePos.load();
        for (int i = 0; i < RetroProcessor::scopeSize; ++i)
        {
            const auto k = (size_t) ((start + i) % RetroProcessor::scopeSize);
            const float d = juce::jmin (1.0f, proc.dryScope[k].load()) * 100;
            const float o = juce::jmin (1.0f, proc.wetScope[k].load()) * 100;
            g.setColour (juce::Colour (0xff1f7a3a));           // original
            g.drawVerticalLine ((int) (x0 + (float) i * w), mid - d, mid + d + 1);
            g.setColour (juce::Colour (0xff5dff8a));           // processed
            g.fillRect (x0 + (float) i * w, mid - o, 1.0f, 2.0f);
            g.fillRect (x0 + (float) i * w, mid + o, 1.0f, 2.0f);
        }

        g.setFont (16.0f);
        g.drawText (status, 44, 64, 690, 20, juce::Justification::left);
        g.drawText (pitchText, 44, 64, 690, 20, juce::Justification::right);
        g.drawText ("IN " + db (proc.inLevel) + "    OUT " + db (proc.outLevel),
                    44, 292, 690, 20, juce::Justification::left);
        if (proc.isRecording())
        {
            g.setColour (juce::Colours::red);
            g.fillEllipse (720, 296, 14, 14);
        }
    }

    void resized() override
    {
        for (int i = 0; i < 6; ++i)
        {
            labels[(size_t) i].setBounds (30 + i * 120, 326, 120, 20);
            knobs[(size_t) i].setBounds (30 + i * 120, 348, 120, 90);
        }
        rec.setBounds (320, 448, 140, 34);
    }

private:
    static juce::String db (const std::atomic<float>& v)
    {
        return juce::String (juce::Decibels::gainToDecibels (v.load(), -60.0f), 1) + " dB";
    }

    void timerCallback() override
    {
        std::array<float, RetroProcessor::pitchSize> x;
        const int start = proc.pitchPos.load();
        for (int i = 0; i < RetroProcessor::pitchSize; ++i)
            x[(size_t) i] = proc.pitchRing[(size_t) ((start + i) % RetroProcessor::pitchSize)].load();

        const float f = detectPitch (x, proc.rate.load());
        pitchText = "F0: --   Nota: --";
        if (f > 0)
        {
            const int midi = juce::roundToInt (69 + 12 * std::log2 (f / 440.0f));
            pitchText = "F0: " + juce::String (f, 1) + " Hz   Nota: "
                      + juce::MidiMessage::getMidiNoteName (midi, true, true, 4);
        }
        const bool on = proc.isRecording();
        rec.setButtonText (on ? "STOP" : "RECORD");
        if (on) status = "Grabando en Documentos/Retro Recordings";
        else if (status.startsWith ("Grabando")) status = "Guardado";
        repaint();
    }

    RetroProcessor& proc;
    std::array<juce::Slider, 6> knobs;
    std::array<juce::Label, 6> labels;
    std::array<std::unique_ptr<APVTS::SliderAttachment>, 6> links;
    juce::TextButton rec { "RECORD" };
    juce::String status { "Listo" }, pitchText;
};

juce::AudioProcessorEditor* RetroProcessor::createEditor() { return new RetroEditor (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new RetroProcessor(); }
