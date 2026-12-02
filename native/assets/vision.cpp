#include "vision.hpp"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/calib3d.hpp>
#include <algorithm>
#include <cmath>
#include <optional>

namespace endfield_map::assets {
namespace {
float median(std::vector<float> values) {
    auto at = values.begin() + values.size() / 2;
    std::nth_element(values.begin(), at, values.end());
    auto m = *at;
    if (values.size() % 2 == 0)
        m = (m + *std::max_element(values.begin(), at)) * .5f;
    return m;
}
std::optional<cv::Vec3f> fit_rim(const cv::Mat &gray, cv::Vec3f circle) {
    cv::Mat basis(360, 3, CV_32F);
    for (int i = 0; i < 360; ++i) {
        auto angle = i * float(CV_PI * 2 / 360);
        basis.at<float>(i, 0) = std::cos(angle);
        basis.at<float>(i, 1) = std::sin(angle);
        basis.at<float>(i, 2) = 1;
    }
    cv::Mat image;
    gray.convertTo(image, CV_32F);
    for (int iteration = 0; iteration < 2; ++iteration) {
        cv::Mat xs(72, 360, CV_32F), ys(72, 360, CV_32F);
        for (int r = 0; r < 72; ++r)
            for (int i = 0; i < 360; ++i) {
                float radius = circle[2] - 9 + r * .25f;
                xs.at<float>(r, i) = circle[0] + radius * basis.at<float>(i, 0);
                ys.at<float>(r, i) = circle[1] + radius * basis.at<float>(i, 1);
            }
        cv::Mat strips;
        cv::remap(image, strips, xs, ys, cv::INTER_LINEAR);
        std::vector<float> radii(360);
        std::vector<bool> visible(360), keep(360);
        for (int i = 0; i < 360; ++i) {
            float contrast = -INFINITY;
            int best = 0;
            for (int r = 10; r < 62; ++r) {
                float v = strips.at<float>(r, i) -
                          .5f * (strips.at<float>(r - 10, i) + strips.at<float>(r + 10, i));
                if (v > contrast) {
                    contrast = v;
                    best = r;
                }
            }
            radii[i] = circle[2] - 9 + best * .25f;
            visible[i] = keep[i] = contrast > 12;
        }
        cv::Mat fit;
        for (int pass = 0; pass < 4; ++pass) {
            int count = int(std::count(keep.begin(), keep.end(), true));
            if (count < 100)
                return {};
            cv::Mat a(count, 3, CV_32F), b(count, 1, CV_32F);
            for (int i = 0, k = 0; i < 360; ++i)
                if (keep[i]) {
                    basis.row(i).copyTo(a.row(k));
                    b.at<float>(k++) = radii[i];
                }
            if (!cv::solve(a, b, fit, cv::DECOMP_SVD))
                return {};
            std::vector<float> residual(360), selected;
            for (int i = 0; i < 360; ++i) {
                residual[i] = std::abs(radii[i] - basis.row(i).dot(fit.t()));
                if (keep[i])
                    selected.push_back(residual[i]);
            }
            float threshold = std::max(.75f, 2 * median(selected));
            for (int i = 0; i < 360; ++i)
                keep[i] = visible[i] && residual[i] <= threshold;
        }
        float dx = 0, dy = 0;
        unsigned count = 0;
        for (int i = 0; i < 360; ++i)
            if (keep[i]) {
                dx += basis.at<float>(i, 0);
                dy += basis.at<float>(i, 1);
                ++count;
            }
        if (count < 100 || std::hypot(dx / count, dy / count) > .45)
            return {};
        circle = {circle[0] + fit.at<float>(0), circle[1] + fit.at<float>(1), fit.at<float>(2)};
    }
    return circle;
}
std::array<double, 2> uv(const Scene &scene, const SampleState &sample) {
    auto &b = scene.config.at("basic");
    auto lo = b.at("worldRectLeftBottom"), hi = b.at("worldRectRightTop");
    double x = sample.x, z = sample.z;
    if (b.value("needInverseXZ", false)) {
        x = sample.z;
        z = -sample.x;
    }
    return {(x - lo["x"].get<double>()) / (hi["x"].get<double>() - lo["x"].get<double>()),
            (hi["y"].get<double>() - z) / (hi["y"].get<double>() - lo["y"].get<double>())};
}
} // namespace
struct VisualTier::Impl {
    cv::Ptr<cv::SIFT> sift = cv::SIFT::create(0, 3, .018);
    struct Layer {
        int tier;
        std::vector<cv::Point2f> points;
        cv::Ptr<cv::FlannBasedMatcher> matcher;
    };
    std::vector<Layer> layers;
    std::string scene_id;
    std::array<int, 4> box{};
    std::uint64_t generation = 0, last_capture = 0, last_circle = 0, candidate_time = 0;
    int candidate = -2;
    std::optional<cv::Vec3f> circle;
    void index(Installation &installed, const Scene &scene, std::array<int, 4> target, const Cancel &cancel) {
        layers.clear();
        scene_id = scene.id;
        box = target;
        std::vector<int> tiers{-1};
        for (auto &[key, name] : scene.tier_names.items())
            tiers.push_back(std::stoi(key));
        for (auto tier : tiers) {
            cancellation(cancel);
            if (plan_rectangles(scene.config, tier).empty())
                continue;
            auto image = installed.patch(scene, tier, target, 1500, cancel);
            cv::Mat gray(image.height, image.width, CV_8UC1);
            for (unsigned y = 0; y < image.height; ++y)
                for (unsigned x = 0; x < image.width; ++x) {
                    const auto *p = image.rgba.data() + (size_t(y) * image.width + x) * 4;
                    gray.at<std::uint8_t>(y, x) =
                        std::uint8_t((.299 * p[0] + .587 * p[1] + .114 * p[2]) * p[3] / 255);
                }
            std::vector<cv::KeyPoint> points;
            cv::Mat descriptors;
            sift->detectAndCompute(gray, cv::noArray(), points, descriptors);
            if (descriptors.rows < 2)
                continue;
            Layer layer{tier,
                        {},
                        cv::makePtr<cv::FlannBasedMatcher>(cv::makePtr<cv::flann::KDTreeIndexParams>(5),
                                                           cv::makePtr<cv::flann::SearchParams>(80))};
            for (auto &p : points)
                layer.points.push_back(p.pt + cv::Point2f(float(target[0]), float(target[1])));
            layer.matcher->add(std::vector<cv::Mat>{descriptors});
            layer.matcher->train();
            layers.push_back(std::move(layer));
        }
    }
};
VisualTier::VisualTier() : impl(std::make_unique<Impl>()) {}
VisualTier::~VisualTier() = default;
Json VisualTier::observe(Installation &installed, const Scene &scene, const SampleState &sample, View rgba,
                         unsigned width, unsigned height, std::uint64_t captured, const Cancel &cancel) {
    auto &s = *impl;
    auto failure = [&](const char *reason) {
        s.candidate = -2;
        s.candidate_time = 0;
        return Json{{"valid", false}, {"captured_ms", captured}, {"reason", reason}};
    };
    require(width == 480 && height == 430 && rgba.size() == size_t(width) * height * 4,
            "Invalid minimap ROI");
    if (!sample.valid || sample.main_hud == 0 || sample.tier >= 0)
        return failure("native-floor-or-hidden");
    if (s.generation != sample.generation) {
        s.generation = sample.generation;
        s.circle.reset();
        s.layers.clear();
        s.last_capture = s.candidate_time = 0;
        s.candidate = -2;
    }
    if (captured <= s.last_capture)
        return failure("repeated-frame");
    s.last_capture = captured;
    auto player = uv(scene, sample);
    if (player[0] < 0 || player[0] > 1 || player[1] < 0 || player[1] > 1)
        return failure("outside-artwork");
    int x = int(std::nearbyint(player[0] * 1500 / 120)) * 120,
        y = int(std::nearbyint(player[1] * 1500 / 120)) * 120;
    std::array<int, 4> box{x - 220, y - 220, x + 220, y + 220};
    if (s.scene_id != scene.id || s.box != box || s.layers.empty()) {
        s.index(installed, scene, box, cancel);
        return failure("indexed");
    }
    cv::Mat source(int(height), int(width), CV_8UC4, const_cast<std::uint8_t *>(rgba.data())), gray;
    cv::cvtColor(source, gray, cv::COLOR_RGBA2GRAY);
    if (!s.circle || captured - s.last_circle >= 1000) {
        s.last_circle = captured;
        cv::Mat smooth;
        cv::GaussianBlur(gray, smooth, {5, 5}, 1.3);
        std::vector<cv::Vec3f> circles;
        cv::HoughCircles(smooth, circles, cv::HOUGH_GRADIENT, 1.2, 55, 90, 42, 95, 135);
        std::optional<cv::Vec3f> fitted;
        for (auto c : circles)
            if (c[0] > 170 && c[0] < 256 && c[1] > 175 && c[1] < 270) {
                fitted = fit_rim(gray, c);
                break;
            }
        if (!fitted || !s.circle ||
            std::hypot((*fitted)[0] - (*s.circle)[0], (*fitted)[1] - (*s.circle)[1]) > 2 ||
            std::abs((*fitted)[2] - (*s.circle)[2]) > 2)
            s.circle = fitted;
    }
    if (!s.circle)
        return failure("minimap-not-found");
    float cx = (*s.circle)[0], cy = (*s.circle)[1], radius = (*s.circle)[2];
    int left = std::max(0, int(cx - radius)), top = std::max(0, int(cy - radius)),
        right = std::min(int(width), int(std::ceil(cx + radius))),
        bottom = std::min(int(height), int(std::ceil(cy + radius)));
    cv::Rect roi(left, top, right - left, bottom - top);
    cv::Mat mask(roi.height, roi.width, CV_8UC1);
    for (int y = 0; y < roi.height; ++y)
        for (int x = 0; x < roi.width; ++x) {
            auto distance = std::hypot(x + left - cx, y + top - cy);
            mask.at<std::uint8_t>(y, x) = distance > radius * .3 && distance < radius * .9 ? 255 : 0;
        }
    std::vector<cv::KeyPoint> query;
    cv::Mat descriptors;
    s.sift->detectAndCompute(gray(roi), mask, query, descriptors);
    if (descriptors.rows < 10)
        return failure("insufficient-terrain");
    for (auto &p : query)
        p.pt += cv::Point2f(float(left), float(top));
    struct Hit {
        int tier, count, matches;
        float residual;
        cv::Point2d center;
    };
    std::vector<Hit> hits;
    for (auto &layer : s.layers) {
        cancellation(cancel);
        std::vector<std::vector<cv::DMatch>> pairs;
        layer.matcher->knnMatch(descriptors, pairs, 2);
        std::vector<cv::DMatch> matches;
        for (auto &pair : pairs)
            if (pair.size() == 2 && pair[0].distance < .77 * pair[1].distance)
                matches.push_back(pair[0]);
        std::sort(matches.begin(), matches.end(), [](auto a, auto b) { return a.distance < b.distance; });
        std::set<std::pair<int, int>> seen;
        std::vector<cv::Point2f> q, r;
        for (auto match : matches) {
            auto p = query[match.queryIdx].pt;
            if (!seen.emplace(int(std::nearbyint(p.x)), int(std::nearbyint(p.y))).second)
                continue;
            q.push_back(p);
            r.push_back(layer.points[match.trainIdx]);
        }
        if (q.size() < 10)
            continue;
        cv::Mat keep;
        auto matrix = cv::estimateAffinePartial2D(q, r, keep, cv::RANSAC, 3.5, 2000, .995);
        if (matrix.empty())
            continue;
        std::vector<cv::Point2f> selected;
        std::vector<float> residual;
        auto transform = [&](cv::Point2f p) {
            return cv::Point2d(
                matrix.at<double>(0, 0) * p.x + matrix.at<double>(0, 1) * p.y + matrix.at<double>(0, 2),
                matrix.at<double>(1, 0) * p.x + matrix.at<double>(1, 1) * p.y + matrix.at<double>(1, 2));
        };
        for (unsigned i = 0; i < q.size(); ++i)
            if (keep.at<std::uint8_t>(i)) {
                selected.push_back(q[i]);
                auto p = transform(q[i]);
                residual.push_back(float(std::hypot(p.x - r[i].x, p.y - r[i].y)));
            }
        if (selected.size() < 10 || selected.size() < q.size() * .55)
            continue;
        auto bounds = cv::boundingRect(selected);
        if (std::min(bounds.width, bounds.height) < radius * .4)
            continue;
        std::vector<cv::Point2f> hull;
        cv::convexHull(selected, hull);
        if (cv::contourArea(hull) < radius * radius * .15)
            continue;
        auto center = transform({cx, cy});
        if (center.x < 0 || center.y < 0 || center.x >= 1500 || center.y >= 1500)
            continue;
        hits.push_back({layer.tier, int(selected.size()), int(q.size()), median(residual), center});
    }
    if (hits.empty())
        return failure("no-consistent-terrain");
    std::sort(hits.begin(), hits.end(), [](auto a, auto b) { return a.count > b.count; });
    auto h = hits[0];
    int runner = hits.size() > 1 ? hits[1].count : 0;
    if (h.count < 15 || h.count < .6 * h.matches || h.residual > 1.75 ||
        (runner && (h.count - runner < 8 || runner >= .65 * h.count))) {
        auto reason = failure("weak-or-ambiguous");
        reason["inliers"] = h.count;
        reason["runner_inliers"] = runner;
        reason["tier"] = h.tier;
        reason["ratio_matches"] = h.matches;
        reason["residual"] = h.residual;
        return reason;
    }
    if (std::hypot(player[0] * 1500 - h.center.x, player[1] * 1500 - h.center.y) > 12)
        return failure("coordinate-mismatch");
    auto &basic = scene.config.at("basic");
    auto lo = basic.at("worldRectLeftBottom"), hi = basic.at("worldRectRightTop");
    double world_a =
               lo["x"].get<double>() + h.center.x / 1500 * (hi["x"].get<double>() - lo["x"].get<double>()),
           world_b =
               hi["y"].get<double>() - h.center.y / 1500 * (hi["y"].get<double>() - lo["y"].get<double>());
    double wx = basic.value("needInverseXZ", false) ? -world_b : world_a,
           wz = basic.value("needInverseXZ", false) ? world_a : world_b;
    if (std::hypot(sample.x - wx, sample.z - wz) > 7)
        return failure("world-position-mismatch");
    int tier = h.tier < 0 ? 0 : h.tier;
    bool confirmed =
        s.candidate == tier && captured > s.candidate_time && captured - s.candidate_time <= 1500;
    s.candidate = tier;
    s.candidate_time = captured;
    return {{"valid", confirmed},       {"tier", tier},
            {"captured_ms", captured},  {"inliers", h.count},
            {"runner_inliers", runner}, {"reason", confirmed ? "matched" : "confirming"}};
}
} // namespace endfield_map::assets
