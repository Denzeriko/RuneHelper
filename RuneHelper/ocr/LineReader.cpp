#include "LineReader.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace
{
constexpr char kMagic[8] = { 'R', 'H', 'O', 'C', 'R', '3', '\0', '\0' };
constexpr int kMinInputWidth = 8;
constexpr int kMaxStride = 64;
constexpr std::uint32_t kMaxInputHeight = 256;
constexpr std::uint32_t kMaxSymbols = 65536;
constexpr std::uint32_t kMaxLayers = 64;
constexpr std::uint32_t kMaxChannels = 4096;
constexpr std::uint32_t kMaxKernel = 32;

struct LayerHeader
{
    std::uint32_t outputs = 0;
    std::uint32_t inputs = 0;
    std::uint32_t kernelHeight = 0;
    std::uint32_t kernelWidth = 0;
    std::uint32_t padHeight = 0;
    std::uint32_t padWidth = 0;
    std::uint32_t poolHeight = 0;
    std::uint32_t poolWidth = 0;
    std::uint32_t relu = 0;

    bool Sane() const
    {
        return outputs >= 1 && outputs <= kMaxChannels && inputs >= 1 && inputs <= kMaxChannels && kernelHeight >= 1 &&
               kernelHeight <= kMaxKernel && kernelWidth >= 1 && kernelWidth <= kMaxKernel && padHeight < kernelHeight &&
               padWidth < kernelWidth && poolHeight >= 1 && poolHeight <= kMaxKernel && poolWidth >= 1 && poolWidth <= kMaxKernel &&
               relu <= 1;
    }
};

static_assert(sizeof(LayerHeader) == 9 * sizeof(std::uint32_t));

class Cursor
{
public:
    explicit Cursor(std::string_view data) : data_(data) {}

    bool Read(void* target, std::size_t size)
    {
        if (offset_ + size > data_.size())
            return false;

        std::memcpy(target, data_.data() + offset_, size);
        offset_ += size;
        return true;
    }

    bool ReadU32(std::uint32_t& value) { return Read(&value, sizeof(value)); }

    bool ReadU8(std::uint8_t& value) { return Read(&value, sizeof(value)); }

private:
    std::string_view data_;
    std::size_t offset_ = 0;
};

float Percentile(std::vector<float>& values, double share)
{
    const double position = share * static_cast<double>(values.size() - 1);
    const std::size_t lower = static_cast<std::size_t>(std::floor(position));
    const std::size_t upper = std::min(values.size() - 1, lower + 1);

    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(lower), values.end());
    const float low = values[lower];

    if (upper == lower)
        return low;

    const float high = *std::min_element(values.begin() + static_cast<std::ptrdiff_t>(lower) + 1, values.end());

    return static_cast<float>(low + (high - low) * (position - static_cast<double>(lower)));
}
}

bool LineReader::Load(std::string_view model)
{
    layers_.clear();
    charset_.clear();

    Cursor cursor(model);
    char magic[8] = {};
    std::uint32_t inputHeight = 0;
    std::uint32_t charsetSize = 0;

    if (!cursor.Read(magic, sizeof(magic)) || std::memcmp(magic, kMagic, sizeof(magic)) != 0 || !cursor.ReadU32(inputHeight) ||
        inputHeight == 0 || inputHeight > kMaxInputHeight || !cursor.ReadU32(charsetSize) || charsetSize == 0 ||
        charsetSize > kMaxSymbols)
    {
        return false;
    }

    std::vector<std::string> charset(charsetSize);

    for (std::string& symbol : charset)
    {
        std::uint8_t length = 0;

        if (!cursor.ReadU8(length) || length == 0)
            return false;

        symbol.resize(length);

        if (!cursor.Read(symbol.data(), length))
            return false;
    }

    std::uint32_t layerCount = 0;

    if (!cursor.ReadU32(layerCount) || layerCount == 0 || layerCount > kMaxLayers)
        return false;

    std::vector<Layer> layers(layerCount);
    int stride = 1;

    for (Layer& layer : layers)
    {
        LayerHeader header;

        if (!cursor.Read(&header, sizeof(header)) || !header.Sane())
            return false;

        layer.outputs = static_cast<int>(header.outputs);
        layer.inputs = static_cast<int>(header.inputs);
        layer.kernelHeight = static_cast<int>(header.kernelHeight);
        layer.kernelWidth = static_cast<int>(header.kernelWidth);
        layer.padHeight = static_cast<int>(header.padHeight);
        layer.padWidth = static_cast<int>(header.padWidth);
        layer.poolHeight = static_cast<int>(header.poolHeight);
        layer.poolWidth = static_cast<int>(header.poolWidth);
        layer.relu = header.relu != 0;
        layer.weights.resize(static_cast<std::size_t>(header.outputs) * header.inputs * header.kernelHeight * header.kernelWidth);
        layer.bias.resize(header.outputs);

        if (!cursor.Read(layer.weights.data(), layer.weights.size() * sizeof(float)) ||
            !cursor.Read(layer.bias.data(), layer.bias.size() * sizeof(float)))
        {
            return false;
        }

        stride *= layer.poolWidth;

        if (stride > kMaxStride)
            return false;
    }

    const int minInputWidth = (kMinInputWidth + stride - 1) / stride * stride;

    if (!Fits(layers, static_cast<int>(inputHeight), minInputWidth, charset.size()))
        return false;

    inputHeight_ = static_cast<int>(inputHeight);
    stride_ = stride;
    charset_ = std::move(charset);
    layers_ = std::move(layers);
    return true;
}

bool LineReader::Fits(const std::vector<Layer>& layers, int inputHeight, int minInputWidth, std::size_t symbols)
{
    if (layers.front().inputs != 1 || layers.back().outputs != static_cast<int>(symbols) + 1)
        return false;

    int height = inputHeight;
    int width = minInputWidth;

    for (std::size_t i = 0; i < layers.size(); ++i)
    {
        const Layer& layer = layers[i];

        if (i > 0 && layer.inputs != layers[i - 1].outputs)
            return false;

        height = (height + 2 * layer.padHeight - layer.kernelHeight + 1) / layer.poolHeight;
        width = (width + 2 * layer.padWidth - layer.kernelWidth + 1) / layer.poolWidth;

        if (height < 1 || width < 1)
            return false;
    }

    return height == 1;
}

cv::Mat LineReader::Prepare(const cv::Mat& gray) const
{
    if (!Loaded() || gray.empty() || gray.type() != CV_8UC1)
        return {};

    const double scale = static_cast<double>(inputHeight_) / gray.rows;
    const int width = std::max(kMinInputWidth, static_cast<int>(std::nearbyint(gray.cols * scale)));

    cv::Mat resized;
    cv::resize(gray, resized, cv::Size(width, inputHeight_), 0, 0, scale < 1.0 ? cv::INTER_AREA : cv::INTER_CUBIC);

    std::vector<float> values(resized.begin<unsigned char>(), resized.end<unsigned char>());
    const float low = Percentile(values, 0.02);
    const float high = Percentile(values, 0.98);
    const float span = std::max(8.0f, high - low);

    cv::Mat input(inputHeight_, width, CV_32F);

    for (int y = 0; y < inputHeight_; ++y)
    {
        const unsigned char* source = resized.ptr<unsigned char>(y);
        float* target = input.ptr<float>(y);

        for (int x = 0; x < width; ++x)
            target[x] = std::clamp((source[x] - low) / span, 0.0f, 1.0f);
    }

    return input;
}

void LineReader::Convolve(const Tensor& input, const Layer& layer, Tensor& output, std::vector<float>& padded)
{
    const int padHeight = layer.padHeight;
    const int padWidth = layer.padWidth;
    output.channels = layer.outputs;
    output.height = input.height + 2 * padHeight - layer.kernelHeight + 1;
    output.width = input.width + 2 * padWidth - layer.kernelWidth + 1;
    output.data.resize(static_cast<std::size_t>(output.channels) * output.height * output.width);

    const int paddedHeight = input.height + 2 * padHeight;
    const int paddedWidth = input.width + 2 * padWidth;
    const float* sourceData = input.data.data();

    if (padHeight != 0 || padWidth != 0)
    {
        padded.assign(static_cast<std::size_t>(input.channels) * paddedHeight * paddedWidth, 0.0f);
        for (int c = 0; c < input.channels; ++c)
        {
            for (int y = 0; y < input.height; ++y)
            {
                std::memcpy(
                    padded.data() + (static_cast<std::size_t>(c) * paddedHeight + y + padHeight) * paddedWidth + padWidth,
                    input.Plane(c) + static_cast<std::size_t>(y) * input.width,
                    sizeof(float) * static_cast<std::size_t>(input.width)
                );
            }
        }
        sourceData = padded.data();
    }

    const int kernelArea = layer.kernelHeight * layer.kernelWidth;
    const std::size_t planeSize = static_cast<std::size_t>(paddedHeight) * paddedWidth;
    const std::size_t outputSize = static_cast<std::size_t>(output.height) * output.width;
    std::fill(output.data.begin(), output.data.end(), 0.0f);

    for (int o = 0; o < output.channels; ++o)
    {
        float* out = output.Plane(o);
        const float* weights = layer.weights.data() + static_cast<std::size_t>(o) * input.channels * kernelArea;

        for (int c = 0; c < input.channels; ++c)
        {
            const float* plane = sourceData + static_cast<std::size_t>(c) * planeSize;
            const float* kernel = weights + static_cast<std::size_t>(c) * kernelArea;
            if (kernelArea == 1 && padHeight == 0 && padWidth == 0)
            {
                const float weight = kernel[0];
                for (std::size_t x = 0; x < outputSize; ++x)
                    out[x] += weight * plane[x];
                continue;
            }

            if (layer.kernelHeight == 3 && layer.kernelWidth == 3)
            {
                for (int y = 0; y < output.height; ++y)
                {
                    const float* row0 = plane + static_cast<std::size_t>(y) * paddedWidth;
                    const float* row1 = row0 + paddedWidth;
                    const float* row2 = row1 + paddedWidth;
                    float* target = out + static_cast<std::size_t>(y) * output.width;
                    for (int x = 0; x < output.width; ++x)
                    {
                        float value = target[x];
                        value += kernel[0] * row0[x];
                        value += kernel[1] * row0[x + 1];
                        value += kernel[2] * row0[x + 2];
                        value += kernel[3] * row1[x];
                        value += kernel[4] * row1[x + 1];
                        value += kernel[5] * row1[x + 2];
                        value += kernel[6] * row2[x];
                        value += kernel[7] * row2[x + 1];
                        value += kernel[8] * row2[x + 2];
                        target[x] = value;
                    }
                }
                continue;
            }

            if (kernelArea == 3)
            {
                const int step = layer.kernelWidth == 3 ? 1 : paddedWidth;
                for (int y = 0; y < output.height; ++y)
                {
                    const float* first = plane + static_cast<std::size_t>(y) * paddedWidth;
                    const float* middle = first + step;
                    const float* last = middle + step;
                    float* target = out + static_cast<std::size_t>(y) * output.width;
                    for (int x = 0; x < output.width; ++x)
                    {
                        float value = target[x];
                        value += kernel[0] * first[x];
                        value += kernel[1] * middle[x];
                        value += kernel[2] * last[x];
                        target[x] = value;
                    }
                }
                continue;
            }

            for (int ky = 0; ky < layer.kernelHeight; ++ky)
            {
                for (int kx = 0; kx < layer.kernelWidth; ++kx)
                {
                    const float weight = kernel[ky * layer.kernelWidth + kx];
                    for (int y = 0; y < output.height; ++y)
                    {
                        const float* source = plane + static_cast<std::size_t>(y + ky) * paddedWidth + kx;
                        float* target = out + static_cast<std::size_t>(y) * output.width;
                        for (int x = 0; x < output.width; ++x)
                            target[x] += weight * source[x];
                    }
                }
            }
        }

        const float bias = layer.bias[static_cast<std::size_t>(o)];
        for (std::size_t x = 0; x < outputSize; ++x)
        {
            const float value = out[x] + bias;
            out[x] = layer.relu ? std::max(0.0f, value) : value;
        }
    }
}

void LineReader::Pool(const Tensor& input, int poolHeight, int poolWidth, Tensor& output)
{
    output.channels = input.channels;
    output.height = input.height / poolHeight;
    output.width = input.width / poolWidth;
    output.data.resize(static_cast<std::size_t>(output.channels) * output.height * output.width);

    for (int c = 0; c < input.channels; ++c)
    {
        const float* in = input.Plane(c);
        float* out = output.Plane(c);

        for (int y = 0; y < output.height; ++y)
        {
            const float* top = in + static_cast<std::size_t>(y) * poolHeight * input.width;
            float* target = out + static_cast<std::size_t>(y) * output.width;

            if (poolHeight == 2 && poolWidth == 2)
            {
                const float* bottom = top + input.width;
                for (int x = 0; x < output.width; ++x)
                {
                    const int i = 2 * x;
                    target[x] = std::max(std::max(top[i], top[i + 1]), std::max(bottom[i], bottom[i + 1]));
                }
                continue;
            }

            if (poolHeight == 2 && poolWidth == 1)
            {
                for (int x = 0; x < output.width; ++x)
                    target[x] = std::max(top[x], top[input.width + x]);
                continue;
            }

            for (int x = 0; x < output.width; ++x)
            {
                const float* cell = top + static_cast<std::size_t>(x) * poolWidth;
                float best = cell[0];

                for (int dy = 0; dy < poolHeight; ++dy)
                {
                    const float* line = cell + static_cast<std::size_t>(dy) * input.width;

                    for (int dx = 0; dx < poolWidth; ++dx)
                        best = std::max(best, line[dx]);
                }

                target[x] = best;
            }
        }
    }
}

LineReader::Tensor LineReader::InputTensor(const cv::Mat& prepared) const
{
    Tensor input;
    input.channels = 1;
    input.height = inputHeight_;
    input.width = (prepared.cols + stride_ - 1) / stride_ * stride_;
    input.data.assign(static_cast<std::size_t>(input.height) * input.width, 1.0f);

    for (int y = 0; y < inputHeight_; ++y)
    {
        std::memcpy(
            input.data.data() + static_cast<std::size_t>(y) * input.width,
            prepared.ptr<float>(y),
            sizeof(float) * static_cast<std::size_t>(prepared.cols)
        );
    }

    return input;
}

LineReader::Result LineReader::Read(const cv::Mat& gray) const
{
    const cv::Mat prepared = Prepare(gray);

    if (prepared.empty())
        return {};

    Tensor tensor = InputTensor(prepared);
    Tensor scratch;
    std::vector<float> padded;

    for (const Layer& layer : layers_)
    {
        Convolve(tensor, layer, scratch, padded);
        std::swap(tensor, scratch);

        if (layer.poolHeight > 1 || layer.poolWidth > 1)
        {
            Pool(tensor, layer.poolHeight, layer.poolWidth, scratch);
            std::swap(tensor, scratch);
        }
    }

    return Decode(tensor, std::min(tensor.width, prepared.cols / stride_));
}

LineReader::Result LineReader::Decode(const Tensor& logits, int steps) const
{
    Result result;
    int previous = 0;
    double confidence = 0.0;
    int emitted = 0;

    for (int step = 0; step < steps; ++step)
    {
        int best = 0;
        float bestValue = logits.Plane(0)[step];

        for (int k = 1; k < logits.channels; ++k)
        {
            const float value = logits.Plane(k)[step];

            if (value > bestValue)
            {
                bestValue = value;
                best = k;
            }
        }

        double sum = 0.0;

        for (int k = 0; k < logits.channels; ++k)
            sum += std::exp(static_cast<double>(logits.Plane(k)[step] - bestValue));

        if (best != 0 && best != previous)
        {
            result.text += charset_[static_cast<std::size_t>(best - 1)];
            confidence += 1.0 / sum;
            ++emitted;
        }

        previous = best;
    }

    result.confidence = emitted > 0 ? static_cast<float>(100.0 * confidence / emitted) : 0.0f;
    return result;
}
