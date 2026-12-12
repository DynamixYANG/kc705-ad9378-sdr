// Minimal plot widget (QPainter): magnitude spectrum in dBFS or time-domain I/Q of a capture.
#pragma once

#include <QWidget>

#include <complex>
#include <vector>

class SpectrumView : public QWidget {
    Q_OBJECT
public:
    enum class Mode { Spectrum, Time };
    explicit SpectrumView(QWidget *parent = nullptr);

    // samples normalised to full scale 1.0; fs in Hz (for the frequency axis)
    void setData(std::vector<std::complex<float>> samples, double fs);
    void setMode(Mode m);
    void setFftSize(int n);
    // peak frequency (Hz) and level (dBFS) of the last spectrum
    double peakHz() const { return peakHz_; }
    double peakDbfs() const { return peakDb_; }

    // Blackman-Harris windowed, Welch-averaged spectrum in dBFS (a full-scale tone reads 0 dBFS), fftshifted.
    static std::vector<double> spectrumDbfs(const std::vector<std::complex<float>> &x, int nfft);

protected:
    void paintEvent(QPaintEvent *) override;

private:
    void recompute();

    std::vector<std::complex<float>> x_;
    std::vector<double> spec_;
    double fs_ = 1.0;
    int nfft_ = 4096;
    Mode mode_ = Mode::Spectrum;
    double peakHz_ = 0, peakDb_ = -200;
};
