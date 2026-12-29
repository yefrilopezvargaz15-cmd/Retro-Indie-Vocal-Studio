#pragma once
#include <juce_audio_utils/juce_audio_utils.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>

class RetroProcessor : public juce::AudioProcessor
{
public:
    RetroProcessor();
    ~RetroProcessor() override { stopRecording(); }

    void prepareToPlay (double sampleRate, int blockSize) override;
    void releaseResources() override { stopRecording(); }
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "Retro Indie Vocal Studio"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    bool startRecording();
    void stopRecording();
    bool isRecording() const { return activeWriter.load() != nullptr; }

    juce::AudioProcessorValueTreeState params;

    // Audio thread writes, UI thread reads
    static constexpr int scopeSize = 512, pitchSize = 2048;
    std::array<std::atomic<float>, scopeSize> dryScope {}, wetScope {};
    std::array<std::atomic<float>, pitchSize> pitchRing {};
    std::atomic<int> scopePos { 0 }, pitchPos { 0 };
    std::atomic<float> inLevel { 0 }, outLevel { 0 };
    std::atomic<double> rate { 0 };

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout layout();
    void updateDsp();

    using Filter = juce::dsp::ProcessorDuplicator<juce::dsp::IIR::Filter<float>,
                                                  juce::dsp::IIR::Coefficients<float>>;
    Filter lowCut, presence;
    juce::dsp::Compressor<float> comp;
    float dryPeak = 0, wetPeak = 0;
    int peakCount = 0;

    juce::TimeSliceThread writerThread { "WAV writer" };
    std::unique_ptr<juce::AudioFormatWriter::ThreadedWriter> writer;
    std::atomic<juce::AudioFormatWriter::ThreadedWriter*> activeWriter { nullptr };
    juce::SpinLock writerLock;
};
