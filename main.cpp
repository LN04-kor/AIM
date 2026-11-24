#include <cstdio>
#include <vector>
#include <cstddef>

float FowardPropagation(const std::vector<float> &weights, const std::vector<float> &inputs, float bias)
{
    if (weights.size() != inputs.size())
    {
        std::fprintf(stderr, "Dimension mismatch\n");
        return 0.0f;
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
    return z >= 0.0f ? z : 0.0f; // leaky ReLU 활성화 함수
}

int main()
{
    std::vector<float> weights = {1.0f, 2.0f, 3.0f};
    std::vector<float> inputs = {0.5f, -0.2f, 0.8f};

    float bias = 0.1f;

    float z = FowardPropagation(weights, inputs, bias);

    float Output = ActivationFunction(z);
    printf("Value: %f\n", Output);
    return 0;
}
