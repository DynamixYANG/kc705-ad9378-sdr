#include "SpectrumView.hpp"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {
void fft(std::vector<std::complex<double>> &a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2 * M_PI / double(len);
        const std::complex<double> wl(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1);
            for (size_t k = 0; k < len / 2; k++) {
                auto u = a[i + k], v = a[i + k + len / 2] * w;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}
} // namespace

SpectrumView::SpectrumView(QWidget *parent) : QWidget(parent)
{
    setMinimumSize(480, 260);
    setAutoFillBackground(true);
}

std::vector<double> SpectrumView::spectrumDbfs(const std::vector<std::complex<float>> &x, int nfft)
{
    std::vector<double> out;
    if (nfft < 16 || (nfft & (nfft - 1)) || x.size() < size_t(nfft)) return out;
    std::vector<double> w(nfft);
    double wsum = 0;
    for (int i = 0; i < nfft; i++) {
        const double t = 2 * M_PI * i / (nfft - 1);
        w[i] = 0.35875 - 0.48829 * std::cos(t) + 0.14128 * std::cos(2 * t) - 0.01168 * std::cos(3 * t);
        wsum += w[i];
    }
    std::vector<double> acc(nfft, 0.0);
    int segs = 0;
    std::vector<std::complex<double>> buf(nfft);
    for (size_t off = 0; off + nfft <= x.size() && segs < 64; off += nfft / 2, segs++) {
        for (int i = 0; i < nfft; i++) buf[i] = std::complex<double>(x[off + i]) * w[i];
        fft(buf);
        for (int i = 0; i < nfft; i++) acc[i] += std::norm(buf[i]);
    }
    out.resize(nfft);
    for (int i = 0; i < nfft; i++) {
        const double p = acc[(i + nfft / 2) % nfft] / segs / (wsum * wsum); // coherent gain normalised
        out[i] = 10 * std::log10(p + 1e-30);
    }
    return out;
}

void SpectrumView::setData(std::vector<std::complex<float>> samples, double fs)
{
    x_ = std::move(samples);
    fs_ = fs > 0 ? fs : 1.0;
    recompute();
}

void SpectrumView::setMode(Mode m)
{
    mode_ = m;
    update();
}

void SpectrumView::setFftSize(int n)
{
    nfft_ = n;
    recompute();
}

void SpectrumView::recompute()
{
    int n = nfft_;
    while (n > 16 && size_t(n) > x_.size()) n >>= 1;
    spec_ = spectrumDbfs(x_, n);
    peakDb_ = -200;
    peakHz_ = 0;
    for (size_t i = 0; i < spec_.size(); i++)
        if (spec_[i] > peakDb_) {
            peakDb_ = spec_[i];
            peakHz_ = (double(i) - double(spec_.size()) / 2) * fs_ / double(spec_.size());
        }
    update();
}

void SpectrumView::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const QRectF r = rect().adjusted(48, 10, -10, -24);
    p.fillRect(rect(), palette().base());
    p.setPen(QColor(128, 128, 128, 80));
    for (int i = 0; i <= 10; i++) {
        const double y = r.top() + r.height() * i / 10, xx = r.left() + r.width() * i / 10;
        p.drawLine(QPointF(r.left(), y), QPointF(r.right(), y));
        p.drawLine(QPointF(xx, r.top()), QPointF(xx, r.bottom()));
    }
    p.setPen(palette().text().color());
    if (mode_ == Mode::Spectrum) {
        for (int i = 0; i <= 10; i++)
            p.drawText(QPointF(4, r.top() + r.height() * i / 10 + 4), QString::number(-i * 14) );
        p.drawText(QPointF(r.left(), r.bottom() + 16), QString("%1 MHz").arg(-fs_ / 2e6, 0, 'f', 2));
        p.drawText(QPointF(r.right() - 70, r.bottom() + 16), QString("%1 MHz").arg(fs_ / 2e6, 0, 'f', 2));
        if (spec_.empty()) return;
        QPainterPath path;
        for (size_t i = 0; i < spec_.size(); i++) {
            const double xx = r.left() + r.width() * double(i) / double(spec_.size() - 1);
            const double y = r.top() + r.height() * std::clamp(-spec_[i] / 140.0, 0.0, 1.0);
            if (i == 0) path.moveTo(xx, y);
            else path.lineTo(xx, y);
        }
        p.setPen(QPen(QColor(31, 119, 180), 1.2));
        p.drawPath(path);
        p.setPen(palette().text().color());
        p.drawText(QPointF(r.left() + 6, r.top() + 14),
                   QString("dBFS, peak %1 dBFS at %2 MHz").arg(peakDb_, 0, 'f', 1).arg(peakHz_ / 1e6, 0, 'f', 3));
    } else {
        const size_t n = std::min<size_t>(x_.size(), 2048);
        p.drawText(QPointF(4, r.top() + 4), "+1");
        p.drawText(QPointF(4, r.bottom()), "-1");
        if (n < 2) return;
        for (int c = 0; c < 2; c++) {
            QPainterPath path;
            for (size_t i = 0; i < n; i++) {
                const double v = c ? x_[i].imag() : x_[i].real();
                const double xx = r.left() + r.width() * double(i) / double(n - 1);
                const double y = r.center().y() - r.height() / 2 * std::clamp(v, -1.0, 1.0);
                if (i == 0) path.moveTo(xx, y);
                else path.lineTo(xx, y);
            }
            p.setPen(QPen(c ? QColor(255, 127, 14) : QColor(31, 119, 180), 1.0));
            p.drawPath(path);
        }
        p.setPen(palette().text().color());
        p.drawText(QPointF(r.left() + 6, r.top() + 14), QString("I (blue) / Q (orange), first %1 samples").arg(n));
    }
}
