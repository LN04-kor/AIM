#include <cstdio>
#include <vector>
#include <cstddef>
#include <stdexcept>

float LossFunction(float prediction, float target)
{
    float diff = prediction - target;
    return diff * diff;
}

float SquaredLossFunction(float prediction, float target)
{
    return 2.0f * (prediction - target);
}

float FowardPropagation(const std::vector<float> &weights, const std::vector<float> &inputs, float bias)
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

float SquaredActivationFunction(float z)
{
    return z >= 0.0f ? 1.0f : 0.01f;
}

int main()
{
    float z = 0.0f;
    float Output = 0.0f;
    std::vector<float> weights = {1.0f, 2.0f, 3.0f};
    std::vector<float> inputs = {0.5f, -0.2f, 0.8f};

    float bias = 0.1f;
    try
    {
        z = FowardPropagation(weights, inputs, bias);
        Output = ActivationFunction(z);
        printf("Value: %f |", Output);
    }
    catch (const std::invalid_argument &e)
    {
        printf("Error: %s\n", e.what());
        return 1;
    }

    printf("Loss: %f\n", LossFunction(Output, 4.0f) * SquaredActivationFunction(z)); // 예측값과 목표값을 비교하여 손실 계산
    return 0;
}
