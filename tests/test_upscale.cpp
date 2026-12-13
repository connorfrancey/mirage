// Texture upscaler (tools/sdkgen/upscale_core.h): classification, conventional resizing, normal map handling, alpha,
// metrics, and model errors. Synthetic images only: no model files are needed.

#include "upscale_core.h"

#include <gtest/gtest.h>

#include <set>

namespace up = mirage::upscale;

namespace
{
	cv::Mat Gradient(int w, int h, int channels)
	{
		cv::Mat m(h, w, CV_MAKETYPE(CV_8U, channels));
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x)
				for (int c = 0; c < channels; ++c)
					m.ptr<uchar>(y)[x * channels + c] = static_cast<uchar>((x * 7 + y * 3 + c * 40) % 190);
		return m;
	}

	// A normal map that curves smoothly: every vector has length 1 before resizing
	cv::Mat SmoothNormals(int w, int h)
	{
		cv::Mat m(h, w, CV_8UC3);
		for (int y = 0; y < h; ++y)
			for (int x = 0; x < w; ++x) {
				const float nx = std::sin(x * 0.3f) * 0.6f, ny = std::cos(y * 0.2f) * 0.6f;
				const float nz = std::sqrt(1.0f - nx * nx - ny * ny);
				m.at<cv::Vec3b>(y, x) = cv::Vec3b(cv::saturate_cast<uchar>((nz * 0.5f + 0.5f) * 255.f),
												  cv::saturate_cast<uchar>((ny * 0.5f + 0.5f) * 255.f),
												  cv::saturate_cast<uchar>((nx * 0.5f + 0.5f) * 255.f));
			}
		return m;
	}
} // namespace

TEST(Upscale, ClassifiesByEngineSettingsFirst)
{
	EXPECT_EQ(up::Classify("TC_NormalMap", "TEXTUREGROUP_World", "m_x.brick"), up::Kind::Normal);
	EXPECT_EQ(up::Classify("TC_Default", "TEXTUREGROUP_UI", "ui.icon"), up::Kind::Ui);
	EXPECT_EQ(up::Classify("TC_Grayscale", "TEXTUREGROUP_World", "m_x.rough"), up::Kind::Grayscale);
	EXPECT_EQ(up::Classify("TC_Default", "TEXTUREGROUP_World", "m_x.brick_d"), up::Kind::Diffuse);
	// The engine's setting beats a misleading name
	EXPECT_EQ(up::Classify("TC_NormalMap", "", "wall_d"), up::Kind::Normal);
}

TEST(Upscale, ClassifiesByNameWithoutSettings)
{
	EXPECT_EQ(up::Classify("", "", "pkg.wall_n"), up::Kind::Normal);
	EXPECT_EQ(up::Classify("", "", "pkg.wall_mask"), up::Kind::Mask);
	EXPECT_EQ(up::Classify("", "", "pkg.wall_spec"), up::Kind::Grayscale);
	EXPECT_EQ(up::Classify("", "", "pkg.wall_d"), up::Kind::Diffuse);
}

TEST(Upscale, ResizeScalesDimensions)
{
	for (const int scale : {2, 4}) {
		const cv::Mat out = up::Resize(Gradient(30, 20, 3), scale, cv::INTER_LANCZOS4);
		EXPECT_EQ(out.cols, 30 * scale);
		EXPECT_EQ(out.rows, 20 * scale);
		EXPECT_EQ(out.type(), CV_8UC3);
	}
}

TEST(Upscale, NormalMapsKeepUnitVectorsAfterResize)
{
	up::Options opt;
	opt.backend = up::Backend::Resize;
	opt.scale = 2;
	const cv::Mat src = SmoothNormals(48, 48);
	const cv::Mat out = up::Process(src, up::Kind::Normal, opt, nullptr);
	EXPECT_EQ(out.cols, 96);
	// 8-bit quantisation limits how exact a vector can be
	EXPECT_LT(up::NormalLengthError(out), 0.02);
}

TEST(Upscale, RenormalizeFixesShortVectorsAndFlatDegenerates)
{
	cv::Mat m(1, 2, CV_8UC3);
	m.at<cv::Vec3b>(0, 0) = cv::Vec3b(160, 128, 128);  // Short vector pointing one way
	m.at<cv::Vec3b>(0, 1) = cv::Vec3b(128, 128, 128);  // Zero length
	up::RenormalizeNormals(m);
	EXPECT_LT(up::NormalLengthError(m(cv::Rect(0, 0, 1, 1))), 0.02);
	EXPECT_EQ(m.at<cv::Vec3b>(0, 1), cv::Vec3b(255, 128, 128));
}

TEST(Upscale, MasksKeepTheirValues)
{
	cv::Mat src(8, 8, CV_8UC1, cv::Scalar(0));
	src(cv::Rect(0, 0, 4, 8)).setTo(255);
	up::Options opt;
	opt.backend = up::Backend::Resize;
	const cv::Mat out = up::Process(src, up::Kind::Mask, opt, nullptr);
	std::set<int> values;
	for (int y = 0; y < out.rows; ++y)
		for (int x = 0; x < out.cols; ++x) values.insert(out.at<uchar>(y, x));
	EXPECT_EQ(values, (std::set<int>{0, 255}));  // Nearest neighbour: no grey edge pixels
}

TEST(Upscale, AlphaChannelSurvives)
{
	cv::Mat src = Gradient(16, 16, 4);
	for (int y = 0; y < 16; ++y)
		for (int x = 0; x < 16; ++x) src.at<cv::Vec4b>(y, x)[3] = x < 8 ? 0 : 255;
	up::Options opt;
	opt.backend = up::Backend::Resize;
	opt.scale = 2;
	const cv::Mat out = up::Process(src, up::Kind::Diffuse, opt, nullptr);
	ASSERT_EQ(out.channels(), 4);
	EXPECT_EQ(out.cols, 32);
	EXPECT_EQ(out.at<cv::Vec4b>(16, 2)[3], 0);     // Left half still transparent
	EXPECT_EQ(out.at<cv::Vec4b>(16, 30)[3], 255);  // Right half still opaque
}

TEST(Upscale, GrayscaleStaysOneChannel)
{
	up::Options opt;
	opt.backend = up::Backend::Resize;
	const cv::Mat out = up::Process(Gradient(10, 10, 1), up::Kind::Grayscale, opt, nullptr);
	EXPECT_EQ(out.channels(), 1);
	EXPECT_EQ(out.cols, 20);
}

TEST(Upscale, RejectsUnsupportedImages)
{
	up::Options opt;
	opt.backend = up::Backend::Resize;
	EXPECT_THROW(up::Process(cv::Mat(), up::Kind::Diffuse, opt, nullptr), std::runtime_error);
	EXPECT_THROW(up::Process(cv::Mat(4, 4, CV_16UC3), up::Kind::Diffuse, opt, nullptr), std::runtime_error);
	EXPECT_THROW(up::Process(cv::Mat(4, 4, CV_8UC2), up::Kind::Diffuse, opt, nullptr), std::runtime_error);
}

TEST(Upscale, MetricsOfIdenticalImages)
{
	const cv::Mat a = Gradient(32, 32, 3);
	const up::Metrics m = up::Compare(a, a);
	EXPECT_DOUBLE_EQ(m.mse, 0.0);
	EXPECT_DOUBLE_EQ(m.mae, 0.0);
	EXPECT_GE(m.psnr, 99.0);
	EXPECT_NEAR(m.ssim, 1.0, 1e-6);
}

TEST(Upscale, MetricsRiseAndFallWithDifference)
{
	const cv::Mat a = Gradient(64, 64, 3);
	const cv::Mat mild = a + cv::Scalar(2, 2, 2), strong = a + cv::Scalar(60, 60, 60);
	const up::Metrics m1 = up::Compare(a, mild), m2 = up::Compare(a, strong);
	EXPECT_NEAR(m1.mae, 2.0, 0.01);
	EXPECT_GT(m1.psnr, m2.psnr);
	EXPECT_GE(m1.ssim, m2.ssim);
	EXPECT_THROW(up::Compare(a, Gradient(32, 32, 3)), std::runtime_error);
}

TEST(Upscale, RoundTripOfASmoothUpscaleIsClose)
{
	const cv::Mat src = SmoothNormals(64, 64);
	const up::Metrics m = up::RoundTrip(src, up::Resize(src, 2, cv::INTER_CUBIC));
	EXPECT_GT(m.psnr, 35.0);
	EXPECT_GT(m.ssim, 0.95);
}

TEST(Upscale, MissingModelIsAnErrorNotACrash)
{
	EXPECT_THROW(up::DnnUpscaler(std::filesystem::temp_directory_path() / "no-such-models", "espcn", 2), std::runtime_error);
}

TEST(Upscale, ModelFileNamesAndInterpolationNames)
{
	EXPECT_EQ(up::ModelFile("espcn", 2), "ESPCN_x2.pb");
	EXPECT_EQ(up::ModelFile("lapsrn", 4), "LAPSRN_x4.pb");
	bool ok = false;
	EXPECT_EQ(up::InterpFromName("Cubic", ok), cv::INTER_CUBIC);
	EXPECT_TRUE(ok);
	up::InterpFromName("bogus", ok);
	EXPECT_FALSE(ok);
}
