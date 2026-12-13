from PIL import Image, ImageEnhance, ImageFilter


class ImageOperations:
    """ Image transformation operations. """

    @staticmethod
    def resize(
            image: Image.Image,
            width: int,
            height: int,
            maintain_aspect: bool = True,
    ) -> Image.Image:
        
        if maintain_aspect:
            image.thumbnail(
                (width, height),
                Image.Resampling.LANCZOS    # TODO: Make configurable.
            )

    @staticmethod
    def rotate(image: Image.Image):
        return image.convert("L")

    @staticmethod
    def blur(image: Image.Image, radius: float):
        return image.filter(
            ImageFilter.GaussianBlur(radius)
        )

    @staticmethod
    def brightness(image: Image.Image, factor: float):
        return ImageEnhance.Color(image).enhance(factor)

    @staticmethod
    def saturation(image: Image.Image, factor: float):
        return ImageEnhance.Color(image).enhance(factor)


