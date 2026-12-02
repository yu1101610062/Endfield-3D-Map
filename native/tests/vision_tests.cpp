#include "assets/vision.hpp"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <iostream>
using namespace endfield_map;
assets::Image fixture(assets::Installation &installed, const assets::Scene &scene, const SampleState &sample,
                      int tier) {
    const auto &basic = scene.config.at("basic");
    double lx = basic.at("worldRectLeftBottom").at("x"), lz = basic.at("worldRectLeftBottom").at("y"),
           hx = basic.at("worldRectRightTop").at("x"), hz = basic.at("worldRectRightTop").at("y");
    double u = (sample.x - lx) / (hx - lx) * 1500, v = (hz - sample.z) / (hz - lz) * 1500;
    int x = int(std::nearbyint(u / 120)) * 120, y = int(std::nearbyint(v / 120)) * 120;
    std::array<int, 4> box{x - 220, y - 220, x + 220, y + 220};
    auto patch = installed.patch(scene, tier, box);
    cv::Mat image(patch.height, patch.width, CV_8UC4, patch.rgba.data()), rgb;
    cv::cvtColor(image, rgb, cv::COLOR_RGBA2RGB);
    auto transform = cv::getRotationMatrix2D({float(u - box[0]), float(v - box[1])}, 25, 1.8);
    transform.at<double>(0, 2) += 210 - (u - box[0]);
    transform.at<double>(1, 2) += 220 - (v - box[1]);
    cv::Mat terrain;
    cv::warpAffine(rgb, terrain, transform, {480, 430}, cv::INTER_LINEAR);
    cv::Mat mask(430, 480, CV_8UC1, cv::Scalar(0)), roi(430, 480, CV_8UC3, cv::Scalar(12, 12, 12));
    cv::circle(mask, {210, 220}, 111, cv::Scalar(255), cv::FILLED);
    terrain.copyTo(roi, mask);
    cv::circle(roi, {210, 220}, 114, cv::Scalar(200, 200, 200), 2, cv::LINE_AA);
    cv::circle(roi, {210, 220}, 8, cv::Scalar(200, 200, 30), cv::FILLED);
    cv::Mat rgba;
    cv::cvtColor(roi, rgba, cv::COLOR_RGB2RGBA);
    return {480, 430, assets::Bytes(rgba.data, rgba.data + rgba.total() * 4)};
}
int wmain(int argc, wchar_t **argv) {
    try {
        if (argc != 2)
            return 2;
        cv::setNumThreads(1);
        assets::Installation installed(argv[1]);
        auto scene = installed.load("map01_lv003");
        SampleState sample;
        sample.generation = 1;
        sample.valid = 1;
        sample.main_hud = 1;
        sample.tier = -1;
        sample.x = 322;
        sample.y = 65;
        sample.z = -725;
        std::strcpy(sample.scene, scene.id.c_str());
        assets::VisualTier recognizer;
        auto image = fixture(installed, scene, sample, -1);
        assets::Json result;
        for (int i = 0; i < 4; ++i)
            result = recognizer.observe(installed, scene, sample, image.rgba, 480, 430, 10000 + i * 250, {});
        std::cout << result.dump() << '\n';
        assets::require(!result.value("valid", false), "Ambiguous shared floor texture was accepted");
        sample.generation = 2;
        sample.x = 374;
        sample.z = -637;
        image = fixture(installed, scene, sample, 31);
        for (int i = 0; i < 4; ++i) {
            result = recognizer.observe(installed, scene, sample, image.rgba, 480, 430, 12000 + i * 250, {});
            std::cout << result.dump() << '\n';
        }
        assets::require(result.value("valid", false) && result.at("tier") == 31,
                        "Native recognizer did not identify authored floor 31");
        sample.x += 35;
        result = recognizer.observe(installed, scene, sample, image.rgba, 480, 430, 13250, {});
        assets::require(!result.value("valid", false),
                        "Visual floor survived inconsistent player coordinates");
        sample.tier = 17;
        result = recognizer.observe(installed, scene, sample, image.rgba, 480, 430, 13500, {});
        assets::require(!result.value("valid", false), "Visual recognition overrode native floor");
        std::cout
            << "Native SIFT recognition, ambiguity and coordinate rejection, native precedence passed\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}