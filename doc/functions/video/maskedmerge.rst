MaskedMerge
===========

.. function::   MaskedMerge(vnode:all clipa, vnode:all clipb, vnode:all mask[, int[] planes, bint first_plane=0, bint premultiplied=0])
   :module: std

   MaskedMerge merges *clipa* with *clipb* using the per pixel weights in the *mask*,
   where 0 means that *clipa* is returned unchanged.
   The *mask* clip is assumed to  be full range for all planes and will be clamped 
   to the 0-1 interval for float formats regardless of the colorspace. This includes UV
   planes.
   If *mask* is a grayscale clip or if *first_plane* is true, the mask's first
   plane will be used as the mask for merging all planes.

   When a single mask plane is applied to a YUV clip with subsampled chroma,
   it's downscaled to the chroma resolution with bilinear resampling. This
   resampling is chroma-location aware: each frame's ``_ChromaLocation``
   property (guessing 0, *left*, when absent) determines the sub-pixel shift
   needed to keep the mask aligned with the luma plane.
   The resampling also follows ``_FieldBased``, siting the chroma per field
   for interlaced frames -- except on the GPU path, which currently always
   sites progressively, so interlaced GPU output differs slightly from the
   CPU path there. Progressive output is identical between the two for
   integer formats, except above 10 bits when the two subsampling factors
   multiplied are 16 or more, as in 4:1:0. The GPU path's single precision
   sums of the mask's taps can put a few chroma samples one off there. In
   float formats the resampled chroma can differ in the last bit, as the two
   paths add the taps in another order, and half precision output can differ
   in its last place in every plane.
   A mask with ``_Field`` set is a single field, and its chroma is sited the
   way that field's chroma is. When the chroma is subsampled vertically, an
   interlaced mask needs an even number of chroma rows, so that each field
   has whole rows.

   If *premultiplied* is set the blending is performed as if *clipb* has been pre-multiplied
   with alpha. In pre-multiplied mode it is an error to try to merge two frames with
   mismatched full and limited range since it will most likely cause horrible unintended
   color shifts. In the other mode it's just a very, very bad idea.

   By default all planes will be
   processed, but it is also possible to specify a list of the *planes* to merge
   in the output. The unprocessed planes will be copied from the first clip.

   *clipa* and *clipb* must have the same dimensions and format, and the *mask* must be the
   same format as the clips or the grayscale equivalent.

   How to apply a mask to the first plane::

      MaskedMerge(clipa=A, clipb=B, mask=Mask, planes=0)

   How to apply the first plane of a mask to the second and third plane::

      MaskedMerge(clipa=A, clipb=B, mask=Mask, planes=[1, 2], first_plane=True)

   The frame properties are copied from *clipa*.
