PreMultiply
===========

.. function::   PreMultiply(vnode:all clip, vnode:all alpha)
   :module: std

   PreMultiply simply multiplies *clip* and *alpha* in order to make it more suitable for
   later operations. This will yield much better results when resizing and a clip with an
   alpha channel and :doc:`MaskedMerge <maskedmerge>` can use it as input. The *alpha* clip
   must be the grayscale format equivalent of *clip*.
   
   Note that limited range pre-multiplied contents excludes the offset. For example with
   8 bit input 60 luma and 128 alpha would be calculated as ((60 - 16) * 128)/255 + 16
   and not (60 * 128)/255.

   When *clip* is a YUV clip with subsampled chroma, *alpha* is resized
   down to the chroma resolution with bilinear resampling before being
   multiplied into the chroma planes. This resampling is chroma-location
   aware: each frame's ``_ChromaLocation`` property (guessing 0, *left*, when
   absent) determines the sub-pixel shift needed to keep *alpha* aligned with
   the luma plane.
   The resampling also follows ``_FieldBased``, siting the chroma per field
   for interlaced frames -- except on the GPU path, which currently always
   sites progressively, so interlaced GPU output differs slightly from the
   CPU path there. Progressive output is identical between the two for
   integer formats, except above 10 bits when the two subsampling factors
   multiplied are 16 or more, as in 4:1:0. The GPU path's single precision
   sums of *alpha*'s taps can put a few chroma samples one off there. In
   float formats the resampled chroma can differ in the last bit, as the two
   paths add the taps in another order, and half precision output can differ
   in its last place in every plane.
   An *alpha* with ``_Field`` set is a single field, and its chroma is sited
   the way that field's chroma is. When the chroma is subsampled vertically,
   an interlaced *alpha* needs an even number of chroma rows, so that each
   field has whole rows.
