#include <cstdio>
#include <vector>
#include <cstddef>
#include <stdexcept>

float SquaredError(float prediction, float target)
{
    float diff = prediction - target;
    return diff * diff;
}

float LossDerivative(float prediction, float target)
{
    return 2.0f * (prediction - target);
}

float ForwardPropagation(const std::vector<float> &weights, const std::vector<float> &inputs, float bias)
{
    if (weights.size() != inputs.size())
    {
        throw std::invalid_argument("weights/inputs size mismatch.");
    }

    float sum = 0.0f;
    for (std::size_t i = 0; i < weights.size(); i += 1)
    {
        sum += weights[i] * inputs[i];
    }

    float z = sum + bias; // 편향치 합산
    return z;
}

float ActivationFunction(float z)
{
    return z >= 0.0f ? z : z * 0.01f; // leaky ReLU 활성화 함수
}

float ActivationDerivative(float z)
{
    return z >= 0.0f ? 1.0f : 0.01f;
}

int main()
{
    float z = 0.0f;
    float output = 0.0f;
    float bias = 0.1f;
    float target = 4.0f;
    float loss = 0.0f;
    float value = 0.0f;
    float gradient = 0.0f;
    std::vector<float> weights = {1.0f, 2.0f, 3.0f};
    std::vector<float> inputs = {0.5f, -0.2f, 0.8f};

    try
    {
        z = ForwardPropagation(weights, inputs, bias);
        output = ActivationFunction(z);
    }
    catch (const std::invalid_argument &e)
    {
        printf("Error: %s\n", e.what());
        return 1;
    }

    value = output;
    loss = SquaredError(output, target);
    gradient = LossDerivative(output, target) * ActivationDerivative(z);

    std::printf("Value: %f | Loss: %f | Gradient: %f\n", value, loss, gradient);

    return 0;
}
